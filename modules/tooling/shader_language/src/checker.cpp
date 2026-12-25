// Semantic checker for L1 LUSL (docs/architecture/shading-language.md). Names resolve in C order.
// Untyped constants follow the Go Programming Language Specification, "Constants"
// (https://go.dev/ref/spec#Constants): a literal has no type until it meets a target, and converts
// only when the target represents its value. Named arguments bind like the Python Language
// Reference, "Calls" (https://docs.python.org/3/reference/expressions.html#calls): positional
// arguments first, then each parameter at most once by name.

#include <ludus/tooling/shader_language/semantic.hpp>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/parse_number.hpp>
#include <ludus/tooling/shader_language/limits.hpp>

#include "internal/access_path.hpp"
#include "internal/analysis.hpp"
#include "internal/call_binding.hpp"
#include "internal/diagnostic_sink.hpp"
#include "internal/fix_builder.hpp"
#include "internal/intrinsics.hpp"
#include "internal/parameter_name.hpp"
#include "internal/scope_table.hpp"
#include "internal/slang_names.hpp"
#include "internal/token_text.hpp"
#include "internal/type_table.hpp"

namespace ludus::tooling::shader_language
{
namespace
{
using foundation::Array;
using foundation::int64;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;
using internal::ComposeMessage;
using internal::ScopeTable;
using internal::TypeTable;

/// Largest int64, the range of untyped integer constants.
constexpr int64 INT64_MAXIMUM = 0x7fffffffffffffff;
/// Smallest int64.
constexpr int64 INT64_MINIMUM = -INT64_MAXIMUM - 1;
/// 2^24, the float32 significand: odd integers above it are not representable.
constexpr int64 FLOAT32_EXACT_INTEGER = int64{1} << 24;
/// 2^11, the float16 significand.
constexpr int64 FLOAT16_EXACT_INTEGER = int64{1} << 11;
/// 2^53, the float64 significand.
constexpr int64 FLOAT64_EXACT_INTEGER = int64{1} << 53;
/// Largest finite float16.
constexpr int64 FLOAT16_MAXIMUM = 65504;
/// Largest int16 and uint16.
constexpr int64 INT16_MAXIMUM = 0x7fff;
constexpr int64 UINT16_MAXIMUM = 0xffff;
/// Largest int32 and uint32.
constexpr int64 INT32_MAXIMUM = 0x7fffffff;
constexpr int64 UINT32_MAXIMUM = 0xffffffff;
/// Base of hexadecimal literals and the value of the digit `a`.
constexpr uint64 HEXADECIMAL_BASE = 16;
constexpr uint64 HEXADECIMAL_LETTER_VALUE = 10;
/// Components a swizzle may name.
constexpr usize MAX_SWIZZLE_COMPONENTS = 4;
/// Arguments of `[threads(x, y, z)]`.
constexpr usize THREAD_GROUP_DIMENSIONS = 3;
/// Most interfaces one conformance search visits, bases included.
constexpr usize MAX_VISITED_INTERFACES = 64;
/// Most atoms of one normalized constraint; clauses are bit sets over them.
constexpr usize MAX_CONSTRAINT_ATOMS = 64;
/// Most clauses of one normal form; larger constraints do not order.
constexpr usize MAX_CONSTRAINT_CLAUSES = 64;
/// Specialization index that names none.
constexpr uint32 NO_INDEX = 0xffffffffU;
/// Longest parameter name considered for spelling suggestions in overload diagnostics.
constexpr usize MAX_PARAMETER_SUGGESTION_LENGTH = 64;
/// Maximum edit distance accepted when suggesting a misspelled parameter name.
constexpr uint32 MAX_PARAMETER_SPELLING_DISTANCE = 3;
/// Overload rank of a label with a dropped prefix: above every sum of constant adaptations.
constexpr uint32 PREFIXED_LABEL_RANK = (MAX_FUNCTION_PARAMETERS + 1) * 2;
/// Minimum ratio divisor between parameter length and edit distance for spelling suggestions.
constexpr usize PARAMETER_SPELLING_RATIO_DIVISOR = 3;

[[nodiscard]] bool IsUpperAscii(char character) noexcept
{
    return character >= 'A' && character <= 'Z';
}

[[nodiscard]] char ToLowerAscii(char character) noexcept
{
    return IsUpperAscii(character) == true ? static_cast<char>(character - 'A' + 'a') : character;
}

/// Strip a leading LUSL parameter direction prefix (`inout`, `out`, `in`) followed by an uppercase letter.
[[nodiscard]] std::string_view StripDirectionPrefix(std::string_view name) noexcept
{
    constexpr std::string_view INOUT_PREFIX = "inout";
    constexpr std::string_view OUT_PREFIX = "out";
    constexpr std::string_view IN_PREFIX = "in";
    if (name.size() > INOUT_PREFIX.size() && name.starts_with(INOUT_PREFIX) == true &&
        IsUpperAscii(name[INOUT_PREFIX.size()]) == true)
    {
        return name.substr(INOUT_PREFIX.size());
    }
    if (name.size() > OUT_PREFIX.size() && name.starts_with(OUT_PREFIX) == true &&
        IsUpperAscii(name[OUT_PREFIX.size()]) == true)
    {
        return name.substr(OUT_PREFIX.size());
    }
    if (name.size() > IN_PREFIX.size() && name.starts_with(IN_PREFIX) == true &&
        IsUpperAscii(name[IN_PREFIX.size()]) == true)
    {
        return name.substr(IN_PREFIX.size());
    }
    return name;
}

/// Case-insensitive Levenshtein distance between two bounded identifier spellings.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): edit distance is symmetric in its two strings.
[[nodiscard]] uint32 EditDistanceIgnoreCase(std::string_view left, std::string_view right) noexcept
{
    if (left.size() > MAX_PARAMETER_SUGGESTION_LENGTH || right.size() > MAX_PARAMETER_SUGGESTION_LENGTH)
    {
        return static_cast<uint32>(MAX_PARAMETER_SUGGESTION_LENGTH + 1);
    }
    foundation::StaticArray<uint32, MAX_PARAMETER_SUGGESTION_LENGTH + 1> previous{};
    foundation::StaticArray<uint32, MAX_PARAMETER_SUGGESTION_LENGTH + 1> current{};
    for (usize j = 0; j <= right.size(); ++j)
    {
        previous[j] = static_cast<uint32>(j);
    }
    for (usize i = 1; i <= left.size(); ++i)
    {
        current[0] = static_cast<uint32>(i);
        const char leftChar = ToLowerAscii(left[i - 1]);
        for (usize j = 1; j <= right.size(); ++j)
        {
            const uint32 substitutionCost = leftChar == ToLowerAscii(right[j - 1]) ? 0U : 1U;
            const uint32 deletion = previous[j] + 1U;
            const uint32 insertion = current[j - 1] + 1U;
            const uint32 substitution = previous[j - 1] + substitutionCost;
            uint32 best = deletion < insertion ? deletion : insertion;
            if (substitution < best)
            {
                best = substitution;
            }
            current[j] = best;
        }
        previous = current;
    }
    return previous[right.size()];
}

/// True when `argumentName` is a plausible misspelling (or direction-prefix omission) of `parameterName`.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): argument name and parameter name are both string views.
[[nodiscard]] bool
IsCloseParameterSpelling(std::string_view argumentName, std::string_view parameterName, uint32& outDistance) noexcept
{
    if (argumentName.empty() == true || parameterName.empty() == true)
    {
        return false;
    }
    const uint32 fullDistance = EditDistanceIgnoreCase(argumentName, parameterName);
    const uint32 strippedDistance =
        EditDistanceIgnoreCase(StripDirectionPrefix(argumentName), StripDirectionPrefix(parameterName));
    const uint32 distance = fullDistance < strippedDistance ? fullDistance : strippedDistance;
    const usize maxLength = argumentName.size() > parameterName.size() ? argumentName.size() : parameterName.size();
    const usize scaledLimit = maxLength / PARAMETER_SPELLING_RATIO_DIVISOR;
    const uint32 maxAllowed = maxLength <= 2
                                  ? 0U
                                  : (scaledLimit < MAX_PARAMETER_SPELLING_DISTANCE ? static_cast<uint32>(scaledLimit)
                                                                                   : MAX_PARAMETER_SPELLING_DISTANCE);
    if (distance > maxAllowed)
    {
        return false;
    }
    outDistance = distance;
    return true;
}

[[nodiscard]] uint32 ComputeCandidatePenalty(const internal::CandidateFailureSummary& summary) noexcept
{
    return summary.UnknownNameCount + summary.DuplicateCount + summary.TooManyCount + summary.TypeMismatchCount +
           summary.MissingRequiredCount;
}

/// Inclusive range of an integer scalar kind; false for kinds whose range exceeds int64.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a minimum and maximum pair, in that order.
[[nodiscard]] bool GetIntegerRange(ScalarKind kind, int64& outMinimum, int64& outMaximum) noexcept
{
    switch (kind)
    {
        case ScalarKind::Int16:
            outMinimum = -INT16_MAXIMUM - 1;
            outMaximum = INT16_MAXIMUM;
            return true;
        case ScalarKind::Uint16:
            outMinimum = 0;
            outMaximum = UINT16_MAXIMUM;
            return true;
        case ScalarKind::Int32:
            outMinimum = -INT32_MAXIMUM - 1;
            outMaximum = INT32_MAXIMUM;
            return true;
        case ScalarKind::Uint32:
            outMinimum = 0;
            outMaximum = UINT32_MAXIMUM;
            return true;
        case ScalarKind::Int64:
            outMinimum = INT64_MINIMUM;
            outMaximum = INT64_MAXIMUM;
            return true;
        case ScalarKind::Uint64:
            outMinimum = 0;
            outMaximum = INT64_MAXIMUM;
            return true;
        default:
            return false;
    }
}

/// Bit mask of the components a swizzle names, or zero when it is not a swizzle of `size`.
[[nodiscard]] uint32 GetSwizzleMask(std::string_view name, uint32 size, bool& outHasRepeat) noexcept
{
    outHasRepeat = false;
    if (name.empty() == true || name.size() > MAX_SWIZZLE_COMPONENTS)
    {
        return 0;
    }
    constexpr std::string_view POSITION = "xyzw";
    constexpr std::string_view COLOR = "rgba";
    const bool isPosition = POSITION.find(name[0]) != std::string_view::npos;
    const std::string_view set = isPosition == true ? POSITION : COLOR;
    uint32 mask = 0;
    for (const char component : name)
    {
        const usize index = set.find(component);
        if (index == std::string_view::npos || index >= size)
        {
            return 0;
        }
        const uint32 bit = uint32{1} << index;
        outHasRepeat = outHasRepeat == true || (mask & bit) != 0;
        mask |= bit;
    }
    return mask;
}

// The checker passes syntax-node, type and symbol indices, three separate uint32 index spaces
// whose parameter names say which is which.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)

/// Per-function checking state.
struct FunctionContext final
{
    uint32 Function = NO_SYMBOL;
    uint32 ReturnType = NO_TYPE;
    uint32 Struct = NO_SYMBOL;
    bool IsMutating = false;
    uint32 LoopDepth = 0;
    uint32 SwitchDepth = 0;
};

/// A writable argument, kept to check aliasing within one call.
struct WritableArgument final
{
    uint32 Node = NO_NODE;
    internal::AccessPath Path;
};

class Checker final
{
public:
    Checker(const PreprocessRequest& request,
            const PreprocessResult& preprocessed,
            const SyntaxTree& tree,
            const CheckOptions& options,
            SemanticModel& outModel) noexcept
        : mRequest(request), mInput(preprocessed), mTree(tree), mOptions(options), mModel(outModel),
          mSink(outModel.Diagnostics, outModel.DroppedDiagnosticCount), mTypes(outModel.Types)
    {
    }

    [[nodiscard]] Status Run() noexcept
    {
        if (mInput.Outcome != Status::Ready || mTree.Outcome != Status::Ready || mTree.Nodes.IsEmpty() == true)
        {
            mSink.ReportError(DiagnosticCode::InvalidRequest,
                              SourceLocation{},
                              SourceLocation{},
                              ComposeMessage("Check needs Ready preprocessing and parsing results"));
            mModel.Outcome = Status::InvalidRequest;
            return mModel.Outcome;
        }
        const usize nodeCount = mTree.Nodes.GetSize();
        if (mTypes.Initialize() == false || mScopes.Initialize() != internal::ScopeOutcome::Ok ||
            mModel.NodeTypes.TryResize(nodeCount, NO_TYPE) == false ||
            mModel.NodeSymbols.TryResize(nodeCount, NO_SYMBOL) == false ||
            mModel.NodeParameters.TryResize(nodeCount, NO_SYMBOL) == false ||
            mModel.NodeCallKinds.TryResize(nodeCount, CallKind::None) == false ||
            mModel.NodeIntegerConstants.TryResize(nodeCount) == false ||
            mModel.NodeTypeArguments.TryResize(nodeCount, NO_SYMBOL) == false || declareIntrinsics() == false)
        {
            mSink.ReportOutOfMemory();
            return finish();
        }
        if (collectSpecializedNames() == false)
        {
            mSink.ReportOutOfMemory();
            return finish();
        }
        for (uint32 declaration = firstChild(0); declaration != NO_NODE && mIsFatal == false;
             declaration = nextSibling(declaration))
        {
            checkDeclaration(declaration, false);
        }
        reportUndefinedFunctions();
        verifyConformances();
        checkSpecializations();
        layoutStageInterfaces();
        // Flow and style rules read a complete, consistent model, so they run only after it checks.
        if (mSink.HasErrors() == false && mSink.HasOutOfMemory() == false && mIsFatal == false)
        {
            mModel.HasFlowResults = true;
            const internal::AnalysisInputs inputs{mRequest, mInput, mTree, mModel};
            if (internal::AnalyzeFlow(inputs, mSink) == false || internal::AnalyzeAtomics(inputs, mSink) == false ||
                internal::AnalyzeSpaces(inputs, mSink) == false)
            {
                mSink.ReportOutOfMemory();
            }
            // Style findings do not stop the uniformity rules; flow errors do.
            const bool isFlowClean = mSink.HasErrors() == false;
            if (internal::CheckStyle(inputs, mOptions.Style, mOptions.Arguments, mSink) == false)
            {
                mSink.ReportOutOfMemory();
            }
            for (uint32 index = 0; index < mModel.Specializations.GetSize() && mSink.HasOutOfMemory() == false; ++index)
            {
                SemanticModel specialized;
                const internal::AnalysisInputs specializedInputs{mRequest, mInput, mTree, specialized};
                if (internal::MakeSpecializedModel(mModel, index, specialized) == false ||
                    internal::AnalyzeSpecializationFlow(specializedInputs,
                                                        mModel.Specializations[index].FirstNode,
                                                        mSink) == false)
                {
                    mSink.ReportOutOfMemory();
                }
            }
            // Uniformity reads summaries of every function, so it runs once the flow rules hold.
            if (isFlowClean == true && mSink.HasOutOfMemory() == false &&
                internal::AnalyzeUniformity(inputs, mSink) == false)
            {
                mSink.ReportOutOfMemory();
            }
            // The visibility advisory runs last, after every error rule, so its bounded warnings
            // never displace an error.
            if (isFlowClean == true && mSink.HasOutOfMemory() == false &&
                internal::AnalyzeVisibilityOrigins(inputs, mSink) == false)
            {
                mSink.ReportOutOfMemory();
            }
        }
        return finish();
    }

private:
    // ----- Tree and token access -----------------------------------------------------------------

    [[nodiscard]] const SyntaxNode& getNode(uint32 node) const noexcept
    {
        return mTree.Nodes[node];
    }

    [[nodiscard]] uint32 firstChild(uint32 node) const noexcept
    {
        return mTree.Nodes[node].FirstChild;
    }

    [[nodiscard]] uint32 nextSibling(uint32 node) const noexcept
    {
        return mTree.Nodes[node].NextSibling;
    }

    [[nodiscard]] SyntaxKind getKind(uint32 node) const noexcept
    {
        return node == NO_NODE ? SyntaxKind::Error : mTree.Nodes[node].Kind;
    }

    [[nodiscard]] std::string_view spell(uint32 token) const noexcept
    {
        if (token == NO_TOKEN || token >= mInput.Tokens.GetSize())
        {
            return {};
        }
        return GetTokenSpelling(mRequest, mInput, mInput.Tokens[token]);
    }

    [[nodiscard]] std::string_view spellNode(uint32 node) const noexcept
    {
        return spell(getNode(node).Token);
    }

    /// First child after the leading Attribute children.
    [[nodiscard]] uint32 skipAttributes(uint32 child) const noexcept
    {
        while (child != NO_NODE && getKind(child) == SyntaxKind::Attribute)
        {
            child = nextSibling(child);
        }
        return child;
    }

    // ----- Diagnostics ---------------------------------------------------------------------------

    void reportAtToken(DiagnosticCode code,
                       uint32 token,
                       const DiagnosticMessage& message,
                       const DiagnosticFix& fix = DiagnosticFix{},
                       uint32 spanBytes = 0) noexcept
    {
        if (token == NO_TOKEN || token >= mInput.Tokens.GetSize())
        {
            mSink.Report(Severity::Error, code, SourceLocation{}, SourceLocation{}, message, fix);
            return;
        }
        const Token& spelled = mInput.Tokens[token];
        SourceLocation expansion;
        if (spelled.ExpansionIndex != NO_EXPANSION && spelled.ExpansionIndex < mInput.Expansions.GetSize())
        {
            expansion = mInput.Expansions[spelled.ExpansionIndex];
        }
        mSink.Report(Severity::Error, code, spelled.Location, expansion, message, fix, spanBytes);
    }

    void report(DiagnosticCode code,
                uint32 node,
                const DiagnosticMessage& message,
                const DiagnosticFix& fix = DiagnosticFix{}) noexcept
    {
        const SyntaxNode& syntax = getNode(node);
        reportAtToken(code, syntax.Token != NO_TOKEN ? syntax.Token : syntax.FirstToken, message, fix);
    }

    /// Report about call argument `argument`, spanning its label, operator and value when they are
    /// spelled together in one file.
    void reportArgument(DiagnosticCode code,
                        uint32 argument,
                        const DiagnosticMessage& message,
                        const DiagnosticFix& fix = DiagnosticFix{}) noexcept
    {
        const SyntaxNode& syntax = getNode(argument);
        reportAtToken(code,
                      syntax.FirstToken,
                      message,
                      fix,
                      internal::GetTokenRangeBytes(mInput, syntax.FirstToken, syntax.LastToken));
    }

    /// The fix that wraps expression `node` as `typeName(...)`.
    [[nodiscard]] DiagnosticFix makeWrapFix(uint32 node, std::string_view typeName) const noexcept
    {
        FixText opening;
        if (opening.TryAssign(typeName) != foundation::StringStatus::Ok ||
            opening.TryAppend("(") != foundation::StringStatus::Ok)
        {
            return DiagnosticFix{};
        }
        internal::FixBuilder fix(mRequest, mInput);
        fix.InsertBefore(getNode(node).FirstToken, opening.GetView());
        fix.InsertAfter(getNode(node).LastToken, ")");
        return fix.GetFix();
    }

    /// True when an explicit conversion from `found` to `expected` exists: both numeric with one shape.
    [[nodiscard]] bool hasExplicitConversion(uint32 expected, uint32 found) const noexcept
    {
        const SemanticType& to = mTypes.Get(expected);
        const SemanticType& from = mTypes.Get(found);
        const bool isNumericShape =
            (to.Kind == TypeKind::Scalar || to.Kind == TypeKind::Vector || to.Kind == TypeKind::Matrix) &&
            to.Scalar != ScalarKind::Bool;
        return isNumericShape == true && from.Kind == to.Kind && from.Rows == to.Rows && from.Columns == to.Columns &&
               from.Scalar != ScalarKind::Bool;
    }

    [[nodiscard]] TypeNameText nameOf(uint32 type) const noexcept
    {
        return FormatTypeName(mModel, type, mRequest, mInput);
    }

    void reportMismatch(uint32 node, uint32 expected, uint32 found) noexcept
    {
        const TypeNameText expectedName = nameOf(expected);
        const TypeNameText foundName = nameOf(found);
        const DiagnosticFix fix = hasExplicitConversion(expected, found) == true
                                      ? makeWrapFix(node, expectedName.GetView())
                                      : DiagnosticFix{};
        report(DiagnosticCode::TypeMismatch,
               node,
               ComposeMessage("expected ",
                              expectedName.GetView(),
                              ", found ",
                              foundName.GetView(),
                              "; LUSL has no implicit conversions, so write ",
                              expectedName.GetView(),
                              "(value)"),
               fix);
    }

    // ----- Symbols -------------------------------------------------------------------------------

    [[nodiscard]] uint32 createSymbol(SymbolKind kind, uint32 nameToken, uint32 declaration) noexcept
    {
        if (mModel.Symbols.GetSize() >= MAX_SYMBOLS)
        {
            reportAtToken(DiagnosticCode::CheckerLimit,
                          nameToken,
                          ComposeMessage("more than ", uint64{MAX_SYMBOLS}, " symbols"));
            mIsFatal = true;
            return NO_SYMBOL;
        }
        Symbol symbol;
        symbol.Kind = kind;
        symbol.NameToken = nameToken;
        symbol.Declaration = declaration;
        symbol.IsExtern = mIsInExtern;
        if (mModel.Symbols.TryAdd(symbol) == false || mNextOverloads.TryAdd(NO_SYMBOL) == false)
        {
            mSink.ReportOutOfMemory();
            mIsFatal = true;
            return NO_SYMBOL;
        }
        const uint32 index = static_cast<uint32>(mModel.Symbols.GetSize() - 1);
        if (declaration != NO_NODE)
        {
            mModel.NodeSymbols[declaration] = index;
        }
        // Extern declarations mirror Slang names, which are valid Slang by definition.
        if (mIsInExtern == false && nameToken != NO_TOKEN && internal::IsReservedSlangName(spell(nameToken)) == true)
        {
            reportAtToken(
                DiagnosticCode::ReservedName,
                nameToken,
                ComposeMessage("'", spell(nameToken), "' is reserved in the generated Slang; choose another name"));
        }
        return index;
    }

    [[nodiscard]] Symbol& getSymbol(uint32 symbol) noexcept
    {
        return mModel.Symbols[symbol];
    }

    [[nodiscard]] std::string_view getSymbolName(uint32 symbol) const noexcept
    {
        if (symbol < mIntrinsicCount)
        {
            return internal::INTRINSICS[symbol].Name;
        }
        return spell(mModel.Symbols[symbol].NameToken);
    }

    /// Bind `symbol` under its name; reports a redeclaration and returns false on conflict.
    [[nodiscard]] bool bindSymbol(uint32 symbol) noexcept
    {
        if (symbol == NO_SYMBOL)
        {
            return false;
        }
        uint32 previous = ScopeTable::UNBOUND;
        const internal::ScopeOutcome outcome = mScopes.TryBind(getSymbolName(symbol), symbol, previous);
        if (outcome != internal::ScopeOutcome::Ok)
        {
            failScope(outcome, mModel.Symbols[symbol].NameToken);
            return false;
        }
        if (previous != ScopeTable::UNBOUND)
        {
            reportAtToken(DiagnosticCode::Redeclaration,
                          mModel.Symbols[symbol].NameToken,
                          ComposeMessage("'", getSymbolName(symbol), "' is already declared in this scope"));
            return false;
        }
        return true;
    }

    void failScope(internal::ScopeOutcome outcome, uint32 token) noexcept
    {
        if (outcome == internal::ScopeOutcome::OutOfMemory)
        {
            mSink.ReportOutOfMemory();
        }
        else
        {
            reportAtToken(DiagnosticCode::CheckerLimit, token, ComposeMessage("too many distinct names"));
        }
        mIsFatal = true;
    }

    [[nodiscard]] bool enterScope() noexcept
    {
        if (mScopes.Enter() != internal::ScopeOutcome::Ok)
        {
            mSink.ReportOutOfMemory();
            mIsFatal = true;
            return false;
        }
        return true;
    }

    [[nodiscard]] bool addMember(uint32 symbol) noexcept
    {
        if (mModel.Members.TryAdd(symbol) == false)
        {
            mSink.ReportOutOfMemory();
            mIsFatal = true;
            return false;
        }
        return true;
    }

    [[nodiscard]] bool declareIntrinsics() noexcept
    {
        for (const internal::IntrinsicSpelling& intrinsic : internal::INTRINSICS)
        {
            (void)intrinsic;
            const uint32 symbol = createSymbol(SymbolKind::Intrinsic, NO_TOKEN, NO_NODE);
            if (symbol == NO_SYMBOL)
            {
                return false;
            }
            ++mIntrinsicCount;
            uint32 previous = ScopeTable::UNBOUND;
            if (mScopes.TryBind(getSymbolName(symbol), symbol, previous) != internal::ScopeOutcome::Ok)
            {
                return false;
            }
        }
        // User declarations live in a scope inside the built-ins, so they may reuse built-in names.
        return mScopes.Enter() == internal::ScopeOutcome::Ok;
    }

    [[nodiscard]] Status finish() noexcept
    {
        Status outcome = Status::Ready;
        if (mSink.HasOutOfMemory() == true)
        {
            outcome = Status::OutOfMemory;
        }
        else if (mSink.HasErrors() == true)
        {
            outcome = Status::Failed;
        }
        mModel.Outcome = outcome;
        return outcome;
    }

    // ----- Types ---------------------------------------------------------------------------------

    [[nodiscard]] const SemanticType& getType(uint32 type) const noexcept
    {
        return mTypes.Get(type);
    }

    [[nodiscard]] bool isError(uint32 type) const noexcept
    {
        return type == NO_TYPE || getType(type).Kind == TypeKind::Error;
    }

    [[nodiscard]] bool isBoolScalar(uint32 type) const noexcept
    {
        return getType(type).Kind == TypeKind::Scalar && getType(type).Scalar == ScalarKind::Bool;
    }

    [[nodiscard]] bool isUntyped(uint32 type) const noexcept
    {
        const TypeKind kind = getType(type).Kind;
        return kind == TypeKind::UntypedInteger || kind == TypeKind::UntypedFloat;
    }

    [[nodiscard]] bool isOpaque(uint32 type) const noexcept
    {
        const SemanticType& shape = getType(type);
        return shape.Kind == TypeKind::Struct && mModel.Symbols[shape.Symbol].IsOpaque == true;
    }

    /// An interface is a constraint, not a value type: report it at `node` and return the error type.
    [[nodiscard]] uint32 rejectInterfaceValue(uint32 type, uint32 node) noexcept
    {
        if (type == NO_TYPE || getType(type).Kind != TypeKind::Interface)
        {
            return type;
        }
        const TypeNameText typeName = nameOf(type);
        report(DiagnosticCode::TypeMismatch,
               node,
               ComposeMessage("'",
                              typeName.GetView(),
                              "' is an interface; constrain a template parameter with it: template <",
                              typeName.GetView(),
                              " T>"));
        return TypeTable::ERROR_TYPE;
    }

    // ----- Interfaces, extensions and templates --------------------------------------------------

    /// The active template parameter named `name`, or NO_SYMBOL.
    [[nodiscard]] uint32 findTemplateParameter(std::string_view name) const noexcept
    {
        for (const uint32 parameter : mTemplateParameters)
        {
            if (getSymbolName(parameter) == name)
            {
                return parameter;
            }
        }
        return NO_SYMBOL;
    }

    /// A member of struct `structSymbol` or of one of its extensions, or NO_SYMBOL.
    [[nodiscard]] uint32 findStructMember(uint32 structSymbol, std::string_view name, SymbolKind kind) const noexcept
    {
        const uint32 member = findMember(structSymbol, name, kind);
        if (member != NO_SYMBOL)
        {
            return member;
        }
        for (const uint32 extension : mExtensions)
        {
            if (mModel.Symbols[extension].Parent == structSymbol)
            {
                const uint32 added = findMember(extension, name, kind);
                if (added != NO_SYMBOL)
                {
                    return added;
                }
            }
        }
        return NO_SYMBOL;
    }

    /// Visit the interfaces `type` conforms to, bases included; stops when `visit` returns true.
    template <typename Visitor>
    [[nodiscard]] bool visitInterfaces(uint32 type, Visitor&& visit) const noexcept
    {
        foundation::StaticArray<uint32, MAX_VISITED_INTERFACES> pending{};
        usize pendingCount = 0;
        pending[pendingCount] = type;
        ++pendingCount;
        usize visited = 0;
        while (pendingCount > 0 && visited < MAX_VISITED_INTERFACES)
        {
            --pendingCount;
            const uint32 current = pending[pendingCount];
            ++visited;
            for (const Conformance& conformance : mModel.Conformances)
            {
                if (conformance.Type != current)
                {
                    continue;
                }
                if (visit(conformance.Interface) == true)
                {
                    return true;
                }
                if (pendingCount < MAX_VISITED_INTERFACES)
                {
                    pending[pendingCount] = mModel.Symbols[conformance.Interface].Type;
                    ++pendingCount;
                }
            }
        }
        return false;
    }

    /// True when `type` conforms to interface `interfaceSymbol`, directly or through bases.
    [[nodiscard]] bool conformsTo(uint32 type, uint32 interfaceSymbol) const noexcept
    {
        return visitInterfaces(type, [interfaceSymbol](uint32 found) noexcept { return found == interfaceSymbol; });
    }

    /// The requirement `name` of kind `kind` that the constraints of type parameter `type` declare.
    [[nodiscard]] uint32 findConstraintMember(uint32 type, std::string_view name, SymbolKind kind) const noexcept
    {
        uint32 member = NO_SYMBOL;
        (void)visitInterfaces(type, [&](uint32 interfaceSymbol) noexcept {
            member = findMember(interfaceSymbol, name, kind);
            return member != NO_SYMBOL;
        });
        return member;
    }

    /// Resolve a Type node that must name an interface; NO_SYMBOL after reporting otherwise.
    [[nodiscard]] uint32 resolveInterface(uint32 node) noexcept
    {
        const uint32 type = resolveType(node);
        if (isError(type) == true)
        {
            return NO_SYMBOL;
        }
        if (getType(type).Kind != TypeKind::Interface)
        {
            const TypeNameText typeName = nameOf(type);
            report(DiagnosticCode::TypeMismatch,
                   node,
                   ComposeMessage("'", typeName.GetView(), "' is not an interface"));
            return NO_SYMBOL;
        }
        return getType(type).Symbol;
    }

    void addConformance(uint32 type, uint32 interfaceSymbol, uint32 declaration) noexcept
    {
        Conformance conformance;
        conformance.Type = type;
        conformance.Interface = interfaceSymbol;
        conformance.Declaration = declaration;
        if (mModel.Conformances.TryAdd(conformance) == false)
        {
            mSink.ReportOutOfMemory();
            mIsFatal = true;
        }
    }

    /// Record the conformances a BaseList child of `node` states for `type`.
    void checkBaseList(uint32 node, uint32 type) noexcept
    {
        for (uint32 child = firstChild(node); child != NO_NODE; child = nextSibling(child))
        {
            if (getKind(child) != SyntaxKind::BaseList)
            {
                continue;
            }
            for (uint32 base = firstChild(child); base != NO_NODE && mIsFatal == false; base = nextSibling(base))
            {
                const uint32 interfaceSymbol = resolveInterface(base);
                if (interfaceSymbol != NO_SYMBOL)
                {
                    addConformance(type, interfaceSymbol, node);
                }
            }
        }
    }

    /// Check the constant and method members of a struct, interface or extension `owner`. Constants
    /// and fields are members first; method slots follow, so a struct's members stay contiguous.
    void checkMembers(uint32 owner, uint32 node, bool isInterface) noexcept
    {
        Array<uint32> methods;
        for (uint32 member = skipAttributes(firstChild(node)); member != NO_NODE && mIsFatal == false;
             member = nextSibling(member))
        {
            if (getKind(member) == SyntaxKind::FunctionDeclaration)
            {
                if (methods.TryAdd(member) == false)
                {
                    mSink.ReportOutOfMemory();
                    mIsFatal = true;
                }
                continue;
            }
            if (getKind(member) != SyntaxKind::VariableDeclaration)
            {
                continue;
            }
            const SyntaxNode& syntax = getNode(member);
            if (syntax.IsStatic == true && syntax.IsConst == true)
            {
                checkMemberConstant(owner, member, isInterface);
            }
            else if (mModel.Symbols[owner].Kind == SymbolKind::Struct)
            {
                checkField(owner, member);
            }
            else
            {
                report(
                    DiagnosticCode::UnsupportedConstruct,
                    member,
                    ComposeMessage("interfaces and extensions declare methods and 'static const' members, not fields"));
            }
        }
        mIncompleteStruct = NO_SYMBOL;
        // A struct's members are contiguous in Members, but method parameters are appended while
        // signatures are checked, so reserve one slot per method after the other members now.
        mNextMethodSlot = static_cast<uint32>(mModel.Members.GetSize());
        if (mModel.Members.TryResize(mModel.Members.GetSize() + methods.GetSize(), NO_SYMBOL) == false)
        {
            mSink.ReportOutOfMemory();
            mIsFatal = true;
            return;
        }
        Array<uint32> methodSymbols;
        for (const uint32 method : methods)
        {
            if (methodSymbols.TryAdd(checkFunctionSignature(method, owner)) == false)
            {
                mSink.ReportOutOfMemory();
                mIsFatal = true;
                return;
            }
        }
        if (isInterface == true)
        {
            return;
        }
        for (usize i = 0; i < methods.GetSize(); ++i)
        {
            checkFunctionBody(methods[i], methodSymbols[i]);
        }
    }

    /// A `static const` member of a struct or extension, or a constant requirement of an interface.
    void checkMemberConstant(uint32 owner, uint32 node, bool isRequirement) noexcept
    {
        const SyntaxNode& syntax = getNode(node);
        rejectAttributes(node, "constants");
        const uint32 typeNode = firstChild(node);
        uint32 type = rejectInterfaceValue(applyArraySizes(resolveType(typeNode), nextSibling(typeNode)), typeNode);
        uint32 initializer = nextSibling(typeNode);
        while (initializer != NO_NODE && getKind(initializer) == SyntaxKind::ArraySize)
        {
            initializer = nextSibling(initializer);
        }
        IntegerConstant value;
        if (isRequirement == true && initializer != NO_NODE)
        {
            report(DiagnosticCode::InvalidInitializer,
                   initializer,
                   ComposeMessage("an interface requires the constant; conforming types give its value"));
        }
        else if (isRequirement == false && mIsInExtern == false)
        {
            if (initializer == NO_NODE || getKind(initializer) == SyntaxKind::VoidInitializer)
            {
                report(DiagnosticCode::NotConstant, node, ComposeMessage("a 'static const' member needs a value"));
            }
            else
            {
                (void)checkExpression(initializer, type);
                (void)coerce(initializer, type, true);
                if (isConstantExpression(initializer) == false)
                {
                    report(DiagnosticCode::NotConstant,
                           initializer,
                           ComposeMessage("a 'static const' member needs a constant value"));
                }
                value = mModel.NodeIntegerConstants[initializer];
            }
        }
        if (findMember(owner, spell(syntax.Token), SymbolKind::Variable) != NO_SYMBOL ||
            findMember(owner, spell(syntax.Token), SymbolKind::Field) != NO_SYMBOL)
        {
            report(DiagnosticCode::Redeclaration,
                   node,
                   ComposeMessage("'", spell(syntax.Token), "' is already a member"));
        }
        const uint32 constant = createSymbol(SymbolKind::Variable, syntax.Token, node);
        if (constant == NO_SYMBOL || addMember(constant) == false)
        {
            return;
        }
        Symbol& declared = getSymbol(constant);
        declared.Type = type;
        declared.IsConstant = true;
        declared.Parent = owner;
        if (value.IsKnown == true)
        {
            declared.HasIntegerValue = true;
            declared.IntegerValue = value.Value;
        }
        ++getSymbol(owner).MemberCount;
        mModel.NodeTypes[node] = type;
    }

    void checkInterface(uint32 node) noexcept
    {
        rejectAttributes(node, "interfaces");
        const uint32 symbol = createSymbol(SymbolKind::Interface, getNode(node).Token, node);
        if (symbol == NO_SYMBOL)
        {
            return;
        }
        uint32 type = NO_TYPE;
        const internal::TypeOutcome outcome = mTypes.TryGetNamed(TypeKind::Interface, ScalarKind::Bool, symbol, type);
        if (outcome != internal::TypeOutcome::Ok)
        {
            (void)failType(outcome, node);
            return;
        }
        getSymbol(symbol).Type = type;
        mModel.NodeTypes[node] = type;
        if (bindSymbol(symbol) == false)
        {
            return;
        }
        checkBaseList(node, type);
        getSymbol(symbol).FirstMember = static_cast<uint32>(mModel.Members.GetSize());
        checkMembers(symbol, node, true);
    }

    void checkExtension(uint32 node) noexcept
    {
        const uint32 typeNode = firstChild(node);
        const uint32 type = resolveType(typeNode);
        if (isError(type) == true)
        {
            return;
        }
        if (getType(type).Kind != TypeKind::Struct)
        {
            const TypeNameText typeName = nameOf(type);
            report(DiagnosticCode::TypeMismatch,
                   typeNode,
                   ComposeMessage("extensions extend structs; '", typeName.GetView(), "' is not a struct"));
            return;
        }
        // The extension is named by its struct, so generated code and diagnostics spell that name.
        const uint32 symbol = createSymbol(SymbolKind::Extension, getNode(typeNode).Token, node);
        if (symbol == NO_SYMBOL || mExtensions.TryAdd(symbol) == false)
        {
            if (symbol != NO_SYMBOL)
            {
                mSink.ReportOutOfMemory();
                mIsFatal = true;
            }
            return;
        }
        getSymbol(symbol).Type = type;
        getSymbol(symbol).Parent = getType(type).Symbol;
        mModel.NodeTypes[node] = type;
        checkBaseList(node, type);
        getSymbol(symbol).FirstMember = static_cast<uint32>(mModel.Members.GetSize());
        checkMembers(symbol, node, false);
    }

    void checkTemplate(uint32 node) noexcept
    {
        Array<uint32> parameters;
        uint32 function = NO_NODE;
        for (uint32 child = firstChild(node); child != NO_NODE && mIsFatal == false; child = nextSibling(child))
        {
            if (getKind(child) == SyntaxKind::FunctionDeclaration)
            {
                function = child;
                continue;
            }
            if (getKind(child) != SyntaxKind::TemplateParameter)
            {
                continue;
            }
            if (parameters.GetSize() >= MAX_TEMPLATE_PARAMETERS)
            {
                report(DiagnosticCode::CheckerLimit,
                       child,
                       ComposeMessage("a template takes at most ", uint64{MAX_TEMPLATE_PARAMETERS}, " parameters"));
                return;
            }
            if (findTemplateParameter(spellNode(child)) != NO_SYMBOL)
            {
                report(DiagnosticCode::Redeclaration,
                       child,
                       ComposeMessage("'", spellNode(child), "' is already a parameter of this template"));
            }
            const uint32 parameter = createSymbol(SymbolKind::TypeParameter, getNode(child).Token, child);
            uint32 type = NO_TYPE;
            if (parameter == NO_SYMBOL ||
                mTypes.TryGetNamed(TypeKind::TypeParameter, ScalarKind::Bool, parameter, type) !=
                    internal::TypeOutcome::Ok ||
                parameters.TryAdd(parameter) == false || mTemplateParameters.TryAdd(parameter) == false)
            {
                mSink.ReportOutOfMemory();
                mIsFatal = true;
                return;
            }
            getSymbol(parameter).Type = type;
            mModel.NodeTypes[child] = type;
            const uint32 constraint = firstChild(child);
            const uint32 conceptSymbol = constraint == NO_NODE ? NO_SYMBOL : findConcept(spellNode(constraint));
            if (conceptSymbol != NO_SYMBOL)
            {
                // `template <Layered M>` applies a one-parameter concept to M; it states no conformance.
                mModel.NodeSymbols[constraint] = conceptSymbol;
                if (getSymbol(conceptSymbol).TypeParameterCount != 1)
                {
                    report(DiagnosticCode::InvalidConstraint,
                           constraint,
                           ComposeMessage("a template parameter's concept takes exactly one type"));
                }
            }
            else if (constraint != NO_NODE)
            {
                const uint32 interfaceSymbol = resolveInterface(constraint);
                if (interfaceSymbol != NO_SYMBOL)
                {
                    addConformance(type, interfaceSymbol, child);
                }
            }
        }
        if (function == NO_NODE)
        {
            mTemplateParameters.Clear();
            return;
        }
        for (uint32 child = firstChild(node); child != NO_NODE; child = nextSibling(child))
        {
            if (getKind(child) == SyntaxKind::RequiresClause)
            {
                validateConstraint(firstChild(child), 0);
            }
        }
        const uint32 symbol = checkFunctionSignature(function, NO_SYMBOL);
        if (symbol != NO_SYMBOL)
        {
            Symbol& declared = getSymbol(symbol);
            declared.FirstTypeParameter = static_cast<uint32>(mModel.TypeParameters.GetSize());
            declared.TypeParameterCount = static_cast<uint32>(parameters.GetSize());
            for (const uint32 parameter : parameters)
            {
                if (mModel.TypeParameters.TryAdd(parameter) == false)
                {
                    mSink.ReportOutOfMemory();
                    mIsFatal = true;
                    return;
                }
                getSymbol(parameter).Parent = symbol;
                if (isDeducible(symbol, getSymbol(parameter).Type) == false)
                {
                    report(DiagnosticCode::TemplateDeduction,
                           getSymbol(parameter).Declaration,
                           ComposeMessage("'",
                                          getSymbolName(parameter),
                                          "' must be the type of a parameter, so calls can deduce it"));
                }
            }
            if (declared.IsDefined == false)
            {
                report(DiagnosticCode::UndefinedFunction,
                       function,
                       ComposeMessage("templates are defined where declared"));
            }
            declared.IsSpecialized = isSpecializedName(spell(declared.NameToken));
            TemplateRecord record;
            record.Function = symbol;
            record.Node = node;
            if (mTemplates.TryAdd(record) == false)
            {
                mSink.ReportOutOfMemory();
                mIsFatal = true;
                return;
            }
        }
        // A specialized template's body is checked once per concrete instance, so a discarded
        // `if constexpr` branch is never type-checked.
        if (symbol == NO_SYMBOL || getSymbol(symbol).IsSpecialized == false)
        {
            checkFunctionBody(function, symbol);
        }
        mTemplateParameters.Clear();
    }

    // ----- Concepts and constraints --------------------------------------------------------------

    /// A template function and the TemplateDeclaration that declares it.
    struct TemplateRecord final
    {
        uint32 Function = NO_SYMBOL;
        uint32 Node = NO_NODE;
    };
    /// A type a specialization or constraint evaluation binds a template parameter to.
    struct Binding final
    {
        uint32 Parameter = NO_SYMBOL;
        uint32 Type = NO_TYPE;
    };

    /// The concept named `name`, or NO_SYMBOL.
    [[nodiscard]] uint32 findConcept(std::string_view name) const noexcept
    {
        const uint32 symbol = mScopes.Find(name);
        return symbol != ScopeTable::UNBOUND && mModel.Symbols[symbol].Kind == SymbolKind::Concept ? symbol : NO_SYMBOL;
    }

    /// The type a specialization binds template parameter `parameter` to, or NO_TYPE.
    [[nodiscard]] uint32 findBinding(uint32 parameter) const noexcept
    {
        if (parameter == NO_SYMBOL)
        {
            return NO_TYPE;
        }
        for (usize i = mBindings.GetSize(); i > 0; --i)
        {
            if (mBindings[i - 1].Parameter == parameter)
            {
                return mBindings[i - 1].Type;
            }
        }
        return NO_TYPE;
    }

    void checkConcept(uint32 node) noexcept
    {
        const uint32 symbol = createSymbol(SymbolKind::Concept, getNode(node).Token, node);
        if (symbol == NO_SYMBOL)
        {
            return;
        }
        Symbol& declared = getSymbol(symbol);
        declared.FirstTypeParameter = static_cast<uint32>(mModel.TypeParameters.GetSize());
        uint32 constraint = NO_NODE;
        for (uint32 child = firstChild(node); child != NO_NODE && mIsFatal == false; child = nextSibling(child))
        {
            if (getKind(child) != SyntaxKind::TemplateParameter)
            {
                constraint = child;
                continue;
            }
            const uint32 parameter = createSymbol(SymbolKind::TypeParameter, getNode(child).Token, child);
            uint32 type = NO_TYPE;
            if (parameter == NO_SYMBOL ||
                mTypes.TryGetNamed(TypeKind::TypeParameter, ScalarKind::Bool, parameter, type) !=
                    internal::TypeOutcome::Ok ||
                mModel.TypeParameters.TryAdd(parameter) == false || mTemplateParameters.TryAdd(parameter) == false)
            {
                mSink.ReportOutOfMemory();
                mIsFatal = true;
                return;
            }
            getSymbol(parameter).Type = type;
            getSymbol(parameter).Parent = symbol;
            ++getSymbol(symbol).TypeParameterCount;
        }
        if (getSymbol(symbol).TypeParameterCount > MAX_TEMPLATE_PARAMETERS)
        {
            report(DiagnosticCode::CheckerLimit,
                   node,
                   ComposeMessage("a concept takes at most ", uint64{MAX_TEMPLATE_PARAMETERS}, " types"));
        }
        validateConstraint(constraint, 0);
        mTemplateParameters.Clear();
        (void)bindSymbol(symbol);
    }

    /// Check that a constraint uses only what evaluation understands: conformance tests, concept
    /// applications, constants, `T::NAME`, and integer and bool operators. Names are resolved
    /// when the constraint is evaluated, where a missing member makes it false.
    void validateConstraint(uint32 node, usize depth) noexcept
    {
        if (node == NO_NODE || depth > MAX_SYNTAX_DEPTH)
        {
            return;
        }
        switch (getKind(node))
        {
            case SyntaxKind::NumberLiteral:
                (void)checkExpression(node, NO_TYPE);
                return;
            case SyntaxKind::BooleanLiteral:
            case SyntaxKind::Name:
            case SyntaxKind::ScopeExpression:
                return;
            case SyntaxKind::ConformanceTest: {
                const uint32 interfaceNode = nextSibling(firstChild(node));
                const uint32 interfaceSymbol = resolveInterface(interfaceNode);
                mModel.NodeSymbols[node] = interfaceSymbol;
                return;
            }
            case SyntaxKind::ConceptApplication: {
                const uint32 conceptSymbol = findConcept(spellNode(node));
                uint32 count = 0;
                for (uint32 argument = firstChild(node); argument != NO_NODE; argument = nextSibling(argument))
                {
                    ++count;
                }
                if (conceptSymbol == NO_SYMBOL || getSymbol(conceptSymbol).TypeParameterCount != count)
                {
                    report(DiagnosticCode::InvalidConstraint,
                           node,
                           ComposeMessage("'", spellNode(node), "' is not a concept of ", uint64{count}, " types"));
                    return;
                }
                mModel.NodeSymbols[node] = conceptSymbol;
                return;
            }
            case SyntaxKind::ParenthesizedExpression:
            case SyntaxKind::UnaryExpression:
            case SyntaxKind::BinaryExpression:
                for (uint32 child = firstChild(node); child != NO_NODE; child = nextSibling(child))
                {
                    validateConstraint(child, depth + 1);
                }
                return;
            default:
                report(
                    DiagnosticCode::InvalidConstraint,
                    node,
                    ComposeMessage("a constraint combines conformance tests (T : Interface), concepts, constants and "
                                   "T::NAME with operators"));
                return;
        }
    }

    /// Outcome of evaluating a constraint or one of its parts.
    struct ConstraintValue final
    {
        /// False when evaluation failed, as for a member the bound type lacks; the part is then false.
        bool IsKnown = false;
        foundation::int64 Value = 0;
    };

    /// Resolve a Type node under the current bindings without reporting; NO_TYPE when unknown.
    [[nodiscard]] uint32 resolveTypeQuietly(uint32 node) const noexcept
    {
        if (node == NO_NODE)
        {
            return NO_TYPE;
        }
        const std::string_view name = spellNode(node);
        const uint32 parameter = findTemplateParameter(name);
        const uint32 bound = findBinding(parameter);
        if (bound != NO_TYPE)
        {
            return bound;
        }
        if (parameter != NO_SYMBOL)
        {
            return mModel.Symbols[parameter].Type;
        }
        const uint32 builtin = mTypes.FindBuiltin(name);
        if (builtin != NO_TYPE)
        {
            return builtin;
        }
        const uint32 symbol = mScopes.Find(name);
        if (symbol != ScopeTable::UNBOUND &&
            (mModel.Symbols[symbol].Kind == SymbolKind::Struct || mModel.Symbols[symbol].Kind == SymbolKind::Enum ||
             mModel.Symbols[symbol].Kind == SymbolKind::Interface))
        {
            return mModel.Symbols[symbol].Type;
        }
        return NO_TYPE;
    }

    /// Evaluate a constraint expression under the current bindings.
    [[nodiscard]] ConstraintValue evaluateConstraint(uint32 node, usize depth) noexcept
    {
        ConstraintValue result;
        if (node == NO_NODE || depth > MAX_CONSTRAINT_DEPTH + MAX_SYNTAX_DEPTH)
        {
            return result;
        }
        switch (getKind(node))
        {
            case SyntaxKind::BooleanLiteral:
                result.IsKnown = true;
                result.Value = spellNode(node) == "true" ? 1 : 0;
                return result;
            case SyntaxKind::NumberLiteral: {
                const IntegerConstant constant = mModel.NodeIntegerConstants[node];
                result.IsKnown = constant.IsKnown;
                result.Value = constant.Value;
                return result;
            }
            case SyntaxKind::Name: {
                const uint32 symbol = mScopes.Find(spellNode(node));
                if (symbol != ScopeTable::UNBOUND && mModel.Symbols[symbol].HasIntegerValue == true)
                {
                    result.IsKnown = true;
                    result.Value = mModel.Symbols[symbol].IntegerValue;
                }
                return result;
            }
            case SyntaxKind::ScopeExpression: {
                const uint32 left = firstChild(node);
                const uint32 right = left == NO_NODE ? NO_NODE : nextSibling(left);
                const uint32 owner = resolveTypeQuietly(left);
                if (right == NO_NODE || owner == NO_TYPE)
                {
                    return result;
                }
                uint32 constant = NO_SYMBOL;
                const SemanticType& shape = getType(owner);
                if (shape.Kind == TypeKind::Struct)
                {
                    constant = findStructMember(shape.Symbol, spellNode(right), SymbolKind::Variable);
                }
                else if (shape.Kind == TypeKind::Enum)
                {
                    constant = findMember(shape.Symbol, spellNode(right), SymbolKind::Enumerator);
                }
                if (constant != NO_SYMBOL && mModel.Symbols[constant].HasIntegerValue == true)
                {
                    result.IsKnown = true;
                    result.Value = mModel.Symbols[constant].IntegerValue;
                }
                return result;
            }
            case SyntaxKind::ConformanceTest: {
                const uint32 type = resolveTypeQuietly(firstChild(node));
                const uint32 interfaceSymbol = mModel.NodeSymbols[node];
                if (type != NO_TYPE && interfaceSymbol != NO_SYMBOL)
                {
                    result.IsKnown = true;
                    result.Value = conformsTo(type, interfaceSymbol) == true ? 1 : 0;
                }
                return result;
            }
            case SyntaxKind::ConceptApplication:
                return evaluateConceptApplication(node, depth);
            case SyntaxKind::ParenthesizedExpression:
                return evaluateConstraint(firstChild(node), depth + 1);
            case SyntaxKind::UnaryExpression: {
                const ConstraintValue operand = evaluateConstraint(firstChild(node), depth + 1);
                const std::string_view operation = spellNode(node);
                if (operand.IsKnown == true && (operation == "-" || operation == "+" || operation == "~"))
                {
                    result.IsKnown = true;
                    result.Value =
                        operation == "-" ? -operand.Value : (operation == "~" ? ~operand.Value : operand.Value);
                }
                return result;
            }
            case SyntaxKind::BinaryExpression:
                return evaluateBinaryConstraint(node, depth);
            default:
                return result;
        }
    }

    [[nodiscard]] ConstraintValue evaluateBinaryConstraint(uint32 node, usize depth) noexcept
    {
        ConstraintValue result;
        const uint32 left = firstChild(node);
        const uint32 right = left == NO_NODE ? NO_NODE : nextSibling(left);
        const std::string_view operation = spellNode(node);
        const ConstraintValue a = evaluateConstraint(left, depth + 1);
        // A part that failed is false, so `(T : Material) && (T::LOBE_COUNT == 1)` is false rather than
        // an error for a type without LOBE_COUNT; `&&` and `||` do not evaluate what they skip.
        if (operation == "&&" || operation == "||")
        {
            const bool isLeftTrue = a.IsKnown == true && a.Value != 0;
            result.IsKnown = true;
            if ((operation == "&&" && isLeftTrue == false) || (operation == "||" && isLeftTrue == true))
            {
                result.Value = isLeftTrue == true ? 1 : 0;
                return result;
            }
            const ConstraintValue b = evaluateConstraint(right, depth + 1);
            result.Value = b.IsKnown == true && b.Value != 0 ? 1 : 0;
            return result;
        }
        const ConstraintValue b = evaluateConstraint(right, depth + 1);
        if (a.IsKnown == false || b.IsKnown == false)
        {
            // Comparisons of failed parts are false as a whole.
            result.IsKnown = operation == "==" || operation == "!=" || operation == "<" || operation == "<=" ||
                             operation == ">" || operation == ">=";
            return result;
        }
        result.IsKnown = true;
        if (operation == "==")
        {
            result.Value = a.Value == b.Value ? 1 : 0;
        }
        else if (operation == "!=")
        {
            result.Value = a.Value != b.Value ? 1 : 0;
        }
        else if (operation == "<")
        {
            result.Value = a.Value < b.Value ? 1 : 0;
        }
        else if (operation == "<=")
        {
            result.Value = a.Value <= b.Value ? 1 : 0;
        }
        else if (operation == ">")
        {
            result.Value = a.Value > b.Value ? 1 : 0;
        }
        else if (operation == ">=")
        {
            result.Value = a.Value >= b.Value ? 1 : 0;
        }
        else
        {
            // Overflow, like any other failure, leaves the part unknown.
            bool isComputed = false;
            if (operation == "+")
            {
                isComputed = foundation::core::TryAdd(a.Value, b.Value, result.Value);
            }
            else if (operation == "-")
            {
                isComputed = foundation::core::TrySubtract(a.Value, b.Value, result.Value);
            }
            else if (operation == "*")
            {
                isComputed = foundation::core::TryMultiply(a.Value, b.Value, result.Value);
            }
            result.IsKnown = isComputed;
        }
        return result;
    }

    /// Bind a concept's parameters to the application's types and evaluate its constraint.
    [[nodiscard]] ConstraintValue evaluateConceptApplication(uint32 node, usize depth) noexcept
    {
        ConstraintValue result;
        const uint32 conceptSymbol =
            mModel.NodeSymbols[node] != NO_SYMBOL ? mModel.NodeSymbols[node] : findConcept(spellNode(node));
        if (conceptSymbol == NO_SYMBOL || depth > MAX_CONSTRAINT_DEPTH ||
            mModel.Symbols[conceptSymbol].Kind != SymbolKind::Concept)
        {
            return result;
        }
        const Symbol& declared = mModel.Symbols[conceptSymbol];
        foundation::StaticArray<uint32, MAX_TEMPLATE_PARAMETERS> types{};
        uint32 count = 0;
        for (uint32 argument = firstChild(node); argument != NO_NODE && count < MAX_TEMPLATE_PARAMETERS;
             argument = nextSibling(argument))
        {
            types[count] = resolveTypeQuietly(argument);
            if (types[count] == NO_TYPE)
            {
                return result;
            }
            ++count;
        }
        if (count != declared.TypeParameterCount)
        {
            return result;
        }
        return evaluateConcept(conceptSymbol, types, depth);
    }

    /// Evaluate `concept` for `types`, one per concept parameter.
    [[nodiscard]] ConstraintValue evaluateConcept(uint32 conceptSymbol,
                                                  const foundation::StaticArray<uint32, MAX_TEMPLATE_PARAMETERS>& types,
                                                  usize depth) noexcept
    {
        const Symbol& declared = mModel.Symbols[conceptSymbol];
        const usize mark = mBindings.GetSize();
        for (uint32 i = 0; i < declared.TypeParameterCount; ++i)
        {
            Binding binding;
            binding.Parameter = mModel.TypeParameters[declared.FirstTypeParameter + i];
            binding.Type = types[i];
            if (mBindings.TryAdd(binding) == false)
            {
                mSink.ReportOutOfMemory();
                mIsFatal = true;
                return ConstraintValue{};
            }
        }
        // Concept parameters are names inside the concept's own constraint only.
        Array<uint32> outer = foundation::Move(mTemplateParameters);
        mTemplateParameters.Clear();
        for (uint32 i = 0; i < declared.TypeParameterCount; ++i)
        {
            (void)mTemplateParameters.TryAdd(mModel.TypeParameters[declared.FirstTypeParameter + i]);
        }
        uint32 constraint = NO_NODE;
        for (uint32 child = firstChild(declared.Declaration); child != NO_NODE; child = nextSibling(child))
        {
            constraint = child;
        }
        const ConstraintValue result = evaluateConstraint(constraint, depth + 1);
        mTemplateParameters = foundation::Move(outer);
        while (mBindings.GetSize() > mark)
        {
            mBindings.RemoveLast();
        }
        ConstraintValue truth;
        truth.IsKnown = true;
        truth.Value = result.IsKnown == true && result.Value != 0 ? 1 : 0;
        return truth;
    }

    /// The template record of template function `function`, or nullptr.
    [[nodiscard]] const TemplateRecord* findTemplateOrNull(uint32 function) const noexcept
    {
        for (const TemplateRecord& record : mTemplates)
        {
            if (record.Function == function)
            {
                return &record;
            }
        }
        return nullptr;
    }

    /// True when the concept constraints and the `requires` clause of template `function` hold for
    /// `typeArguments`.
    [[nodiscard]] bool
    satisfiesConcepts(uint32 function,
                      const foundation::StaticArray<uint32, MAX_TEMPLATE_PARAMETERS>& typeArguments) noexcept
    {
        const TemplateRecord* recordOrNull = findTemplateOrNull(function);
        if (recordOrNull == nullptr)
        {
            return true;
        }
        const Symbol& declared = mModel.Symbols[function];
        const usize mark = mBindings.GetSize();
        for (uint32 i = 0; i < declared.TypeParameterCount; ++i)
        {
            Binding binding;
            binding.Parameter = mModel.TypeParameters[declared.FirstTypeParameter + i];
            binding.Type = typeArguments[i];
            if (mBindings.TryAdd(binding) == false)
            {
                mSink.ReportOutOfMemory();
                mIsFatal = true;
                return false;
            }
        }
        Array<uint32> outer = foundation::Move(mTemplateParameters);
        mTemplateParameters.Clear();
        for (uint32 i = 0; i < declared.TypeParameterCount; ++i)
        {
            (void)mTemplateParameters.TryAdd(mModel.TypeParameters[declared.FirstTypeParameter + i]);
        }
        bool isSatisfied = true;
        uint32 position = 0;
        for (uint32 child = firstChild(recordOrNull->Node); child != NO_NODE && isSatisfied == true;
             child = nextSibling(child))
        {
            if (getKind(child) == SyntaxKind::TemplateParameter)
            {
                const uint32 constraint = firstChild(child);
                const uint32 conceptSymbol = constraint == NO_NODE ? NO_SYMBOL : mModel.NodeSymbols[constraint];
                if (conceptSymbol != NO_SYMBOL && mModel.Symbols[conceptSymbol].Kind == SymbolKind::Concept)
                {
                    foundation::StaticArray<uint32, MAX_TEMPLATE_PARAMETERS> types{};
                    types[0] = typeArguments[position];
                    const ConstraintValue value = evaluateConcept(conceptSymbol, types, 0);
                    isSatisfied = value.Value != 0;
                }
                ++position;
            }
            else if (getKind(child) == SyntaxKind::RequiresClause)
            {
                const ConstraintValue value = evaluateConstraint(firstChild(child), 0);
                isSatisfied = value.IsKnown == true && value.Value != 0;
            }
        }
        mTemplateParameters = foundation::Move(outer);
        while (mBindings.GetSize() > mark)
        {
            mBindings.RemoveLast();
        }
        return isSatisfied;
    }

    // ----- Constraint ordering -------------------------------------------------------------------

    /// One atomic constraint of a normalized template constraint.
    struct ConstraintAtom final
    {
        /// True for `T : Interface`; false for any other expression, identified by its node.
        bool IsConformance = false;
        /// The template parameter position a conformance tests.
        uint32 Position = 0;
        /// The interface of a conformance, or the node of an expression atom.
        uint32 Subject = NO_SYMBOL;
        /// For an expression atom, the template position of each concept parameter it reads.
        foundation::StaticArray<uint32, MAX_TEMPLATE_PARAMETERS> Mapping{};
    };

    /// A normalized constraint: atoms and the disjunctive and conjunctive normal forms over them.
    struct NormalizedConstraint final
    {
        Array<ConstraintAtom> Atoms;
        /// Each clause is a bit set over Atoms.
        Array<foundation::uint64> Disjuncts;
        Array<foundation::uint64> Conjuncts;
        bool IsTooLarge = false;
    };

    /// Normalize expression `node` with concept parameters mapped to template positions; the
    /// disjunctive and conjunctive forms are produced into `outDnf` and `outCnf`.
    void normalize(uint32 node,
                   const foundation::StaticArray<uint32, MAX_TEMPLATE_PARAMETERS>& mapping,
                   uint32 conceptOwner,
                   NormalizedConstraint& inoutResult,
                   Array<foundation::uint64>& outDnf,
                   Array<foundation::uint64>& outCnf,
                   usize depth) noexcept
    {
        outDnf.Clear();
        outCnf.Clear();
        if (node == NO_NODE || depth > MAX_CONSTRAINT_DEPTH + MAX_SYNTAX_DEPTH || inoutResult.IsTooLarge == true)
        {
            inoutResult.IsTooLarge = true;
            return;
        }
        const SyntaxKind kind = getKind(node);
        if (kind == SyntaxKind::ParenthesizedExpression)
        {
            normalize(firstChild(node), mapping, conceptOwner, inoutResult, outDnf, outCnf, depth + 1);
            return;
        }
        if (kind == SyntaxKind::BinaryExpression && (spellNode(node) == "&&" || spellNode(node) == "||"))
        {
            Array<foundation::uint64> leftDnf;
            Array<foundation::uint64> leftCnf;
            Array<foundation::uint64> rightDnf;
            Array<foundation::uint64> rightCnf;
            const uint32 left = firstChild(node);
            normalize(left, mapping, conceptOwner, inoutResult, leftDnf, leftCnf, depth + 1);
            normalize(nextSibling(left), mapping, conceptOwner, inoutResult, rightDnf, rightCnf, depth + 1);
            const bool isAnd = spellNode(node) == "&&";
            // AND: DNF is the product of the DNFs, CNF the union of the CNFs; OR is the dual.
            combineProduct(isAnd == true ? leftDnf : leftCnf,
                           isAnd == true ? rightDnf : rightCnf,
                           isAnd == true ? outDnf : outCnf,
                           inoutResult);
            combineUnion(isAnd == true ? leftCnf : leftDnf,
                         isAnd == true ? rightCnf : rightDnf,
                         isAnd == true ? outCnf : outDnf,
                         inoutResult);
            return;
        }
        if (kind == SyntaxKind::ConceptApplication && mModel.NodeSymbols[node] != NO_SYMBOL)
        {
            // Expand the concept with its parameters mapped through the arguments.
            const uint32 conceptSymbol = mModel.NodeSymbols[node];
            const Symbol& declared = mModel.Symbols[conceptSymbol];
            foundation::StaticArray<uint32, MAX_TEMPLATE_PARAMETERS> inner{};
            uint32 count = 0;
            bool isMapped = true;
            for (uint32 argument = firstChild(node); argument != NO_NODE && count < MAX_TEMPLATE_PARAMETERS;
                 argument = nextSibling(argument))
            {
                inner[count] = mapPosition(argument, mapping, conceptOwner);
                isMapped = isMapped == true && inner[count] != internal::NO_TYPE_PARAMETER;
                ++count;
            }
            if (isMapped == true && count == declared.TypeParameterCount)
            {
                uint32 constraint = NO_NODE;
                for (uint32 child = firstChild(declared.Declaration); child != NO_NODE; child = nextSibling(child))
                {
                    constraint = child;
                }
                normalize(constraint, inner, conceptSymbol, inoutResult, outDnf, outCnf, depth + 1);
                return;
            }
        }
        ConstraintAtom atom;
        if (kind == SyntaxKind::ConformanceTest && mModel.NodeSymbols[node] != NO_SYMBOL)
        {
            const uint32 position = mapPosition(firstChild(node), mapping, conceptOwner);
            if (position != internal::NO_TYPE_PARAMETER)
            {
                atom.IsConformance = true;
                atom.Position = position;
                atom.Subject = mModel.NodeSymbols[node];
            }
        }
        if (atom.IsConformance == false)
        {
            atom.Subject = node;
            atom.Mapping = mapping;
        }
        addAtomClause(atom, inoutResult, outDnf, outCnf);
    }

    /// The template position a concept argument or conformance subject names, or NO_TYPE_PARAMETER.
    [[nodiscard]] uint32 mapPosition(uint32 typeNode,
                                     const foundation::StaticArray<uint32, MAX_TEMPLATE_PARAMETERS>& mapping,
                                     uint32 conceptOwner) const noexcept
    {
        const std::string_view name = spellNode(typeNode);
        const Symbol& owner = mModel.Symbols[conceptOwner];
        for (uint32 i = 0; i < owner.TypeParameterCount; ++i)
        {
            if (getSymbolName(mModel.TypeParameters[owner.FirstTypeParameter + i]) == name)
            {
                return mapping[i];
            }
        }
        return internal::NO_TYPE_PARAMETER;
    }

    void addAtomClause(const ConstraintAtom& atom,
                       NormalizedConstraint& inoutResult,
                       Array<foundation::uint64>& outDnf,
                       Array<foundation::uint64>& outCnf) noexcept
    {
        if (inoutResult.Atoms.GetSize() >= MAX_CONSTRAINT_ATOMS)
        {
            inoutResult.IsTooLarge = true;
            return;
        }
        const foundation::uint64 bit = foundation::uint64{1} << inoutResult.Atoms.GetSize();
        if (inoutResult.Atoms.TryAdd(atom) == false || outDnf.TryAdd(bit) == false || outCnf.TryAdd(bit) == false)
        {
            inoutResult.IsTooLarge = true;
        }
    }

    static void combineUnion(const Array<foundation::uint64>& left,
                             const Array<foundation::uint64>& right,
                             Array<foundation::uint64>& outClauses,
                             NormalizedConstraint& inoutResult) noexcept
    {
        for (const foundation::uint64 clause : left)
        {
            if (outClauses.GetSize() >= MAX_CONSTRAINT_CLAUSES || outClauses.TryAdd(clause) == false)
            {
                inoutResult.IsTooLarge = true;
                return;
            }
        }
        for (const foundation::uint64 clause : right)
        {
            if (outClauses.GetSize() >= MAX_CONSTRAINT_CLAUSES || outClauses.TryAdd(clause) == false)
            {
                inoutResult.IsTooLarge = true;
                return;
            }
        }
    }

    static void combineProduct(const Array<foundation::uint64>& left,
                               const Array<foundation::uint64>& right,
                               Array<foundation::uint64>& outClauses,
                               NormalizedConstraint& inoutResult) noexcept
    {
        for (const foundation::uint64 a : left)
        {
            for (const foundation::uint64 b : right)
            {
                if (outClauses.GetSize() >= MAX_CONSTRAINT_CLAUSES || outClauses.TryAdd(a | b) == false)
                {
                    inoutResult.IsTooLarge = true;
                    return;
                }
            }
        }
    }

    /// Normalize the whole constraint of template `function`: its interface and concept
    /// constraints and its `requires` clause, conjoined.
    void normalizeTemplate(uint32 function, NormalizedConstraint& outResult) noexcept
    {
        outResult = NormalizedConstraint{};
        Array<foundation::uint64> dnf;
        Array<foundation::uint64> cnf;
        // An empty constraint is true: one empty disjunct, no conjuncts.
        if (dnf.TryAdd(0) == false)
        {
            outResult.IsTooLarge = true;
            return;
        }
        const Symbol& declared = mModel.Symbols[function];
        const TemplateRecord* recordOrNull = findTemplateOrNull(function);
        const auto conjoin = [&](const Array<foundation::uint64>& partDnf,
                                 const Array<foundation::uint64>& partCnf) noexcept {
            Array<foundation::uint64> productDnf;
            combineProduct(dnf, partDnf, productDnf, outResult);
            dnf = foundation::Move(productDnf);
            combineUnion(Array<foundation::uint64>{}, partCnf, cnf, outResult);
        };
        for (uint32 i = 0; i < declared.TypeParameterCount; ++i)
        {
            const uint32 type = mModel.Symbols[mModel.TypeParameters[declared.FirstTypeParameter + i]].Type;
            for (const Conformance& conformance : mModel.Conformances)
            {
                if (conformance.Type != type)
                {
                    continue;
                }
                ConstraintAtom atom;
                atom.IsConformance = true;
                atom.Position = i;
                atom.Subject = conformance.Interface;
                Array<foundation::uint64> partDnf;
                Array<foundation::uint64> partCnf;
                addAtomClause(atom, outResult, partDnf, partCnf);
                conjoin(partDnf, partCnf);
            }
        }
        if (recordOrNull != nullptr)
        {
            foundation::StaticArray<uint32, MAX_TEMPLATE_PARAMETERS> identity{};
            for (uint32 i = 0; i < MAX_TEMPLATE_PARAMETERS; ++i)
            {
                identity[i] = i;
            }
            uint32 position = 0;
            for (uint32 child = firstChild(recordOrNull->Node); child != NO_NODE; child = nextSibling(child))
            {
                Array<foundation::uint64> partDnf;
                Array<foundation::uint64> partCnf;
                if (getKind(child) == SyntaxKind::TemplateParameter)
                {
                    const uint32 constraint = firstChild(child);
                    const uint32 conceptSymbol = constraint == NO_NODE ? NO_SYMBOL : mModel.NodeSymbols[constraint];
                    if (conceptSymbol != NO_SYMBOL && mModel.Symbols[conceptSymbol].Kind == SymbolKind::Concept)
                    {
                        foundation::StaticArray<uint32, MAX_TEMPLATE_PARAMETERS> inner{};
                        inner[0] = position;
                        uint32 body = NO_NODE;
                        for (uint32 part = firstChild(mModel.Symbols[conceptSymbol].Declaration); part != NO_NODE;
                             part = nextSibling(part))
                        {
                            body = part;
                        }
                        normalize(body, inner, conceptSymbol, outResult, partDnf, partCnf, 0);
                        conjoin(partDnf, partCnf);
                    }
                    ++position;
                }
                else if (getKind(child) == SyntaxKind::RequiresClause)
                {
                    normalize(firstChild(child), identity, function, outResult, partDnf, partCnf, 0);
                    conjoin(partDnf, partCnf);
                }
            }
        }
        outResult.Disjuncts = foundation::Move(dnf);
        outResult.Conjuncts = foundation::Move(cnf);
    }

    /// True when atom `a` implies atom `b`: the same expression, or conformance to an interface
    /// that inherits the other.
    [[nodiscard]] bool implies(const ConstraintAtom& a, const ConstraintAtom& b) const noexcept
    {
        if (a.IsConformance != b.IsConformance)
        {
            return false;
        }
        if (a.IsConformance == true)
        {
            return a.Position == b.Position &&
                   (a.Subject == b.Subject || conformsTo(mModel.Symbols[a.Subject].Type, b.Subject) == true);
        }
        if (a.Subject != b.Subject)
        {
            return false;
        }
        for (uint32 i = 0; i < MAX_TEMPLATE_PARAMETERS; ++i)
        {
            if (a.Mapping[i] != b.Mapping[i])
            {
                return false;
            }
        }
        return true;
    }

    /// C++20 subsumption ([temp.constr.order]): every disjunct of `p` has an atom implying an atom
    /// of every conjunct of `q`.
    [[nodiscard]] bool subsumes(const NormalizedConstraint& p, const NormalizedConstraint& q) const noexcept
    {
        if (p.IsTooLarge == true || q.IsTooLarge == true)
        {
            return false;
        }
        for (const foundation::uint64 disjunct : p.Disjuncts)
        {
            for (const foundation::uint64 conjunct : q.Conjuncts)
            {
                bool isCovered = false;
                for (usize a = 0; a < p.Atoms.GetSize() && isCovered == false; ++a)
                {
                    if ((disjunct & (foundation::uint64{1} << a)) == 0)
                    {
                        continue;
                    }
                    for (usize b = 0; b < q.Atoms.GetSize() && isCovered == false; ++b)
                    {
                        isCovered =
                            (conjunct & (foundation::uint64{1} << b)) != 0 && implies(p.Atoms[a], q.Atoms[b]) == true;
                    }
                }
                if (isCovered == false)
                {
                    return false;
                }
            }
        }
        return true;
    }

    /// Among `candidates` of equal cost, the one whose constraints subsume every other's while no
    /// other's subsume it; NO_SYMBOL when no candidate is most constrained.
    [[nodiscard]] uint32 pickMostConstrained(const Array<uint32>& candidates) noexcept
    {
        Array<NormalizedConstraint> forms;
        if (forms.TryResize(candidates.GetSize()) == false)
        {
            mSink.ReportOutOfMemory();
            mIsFatal = true;
            return NO_SYMBOL;
        }
        for (usize i = 0; i < candidates.GetSize(); ++i)
        {
            normalizeTemplate(candidates[i], forms[i]);
        }
        for (usize i = 0; i < candidates.GetSize(); ++i)
        {
            bool isBest = true;
            for (usize j = 0; j < candidates.GetSize() && isBest == true; ++j)
            {
                isBest = i == j || (subsumes(forms[i], forms[j]) == true && subsumes(forms[j], forms[i]) == false);
            }
            if (isBest == true)
            {
                return candidates[i];
            }
        }
        return NO_SYMBOL;
    }

    // ----- Specialization ------------------------------------------------------------------------

    /// Record the names of templates that are specialized per concrete type: those with concept or
    /// `requires` constraints or `if constexpr`, then, transitively, templates that call one by name.
    [[nodiscard]] bool collectSpecializedNames() noexcept
    {
        Array<std::string_view> concepts;
        for (uint32 declaration = firstChild(0); declaration != NO_NODE; declaration = nextSibling(declaration))
        {
            if (getKind(declaration) == SyntaxKind::ConceptDeclaration &&
                concepts.TryAdd(spellNode(declaration)) == false)
            {
                return false;
            }
        }
        bool isChanged = true;
        while (isChanged == true)
        {
            isChanged = false;
            for (uint32 declaration = firstChild(0); declaration != NO_NODE; declaration = nextSibling(declaration))
            {
                if (getKind(declaration) != SyntaxKind::TemplateDeclaration)
                {
                    continue;
                }
                uint32 function = NO_NODE;
                bool isSpecialized = false;
                for (uint32 child = firstChild(declaration); child != NO_NODE; child = nextSibling(child))
                {
                    if (getKind(child) == SyntaxKind::RequiresClause)
                    {
                        isSpecialized = true;
                    }
                    else if (getKind(child) == SyntaxKind::TemplateParameter && firstChild(child) != NO_NODE)
                    {
                        for (const std::string_view conceptSymbol : concepts)
                        {
                            isSpecialized = isSpecialized == true || spellNode(firstChild(child)) == conceptSymbol;
                        }
                    }
                    else if (getKind(child) == SyntaxKind::FunctionDeclaration)
                    {
                        function = child;
                    }
                }
                if (function == NO_NODE || isSpecializedName(spellNode(function)) == true)
                {
                    continue;
                }
                isSpecialized = isSpecialized == true || containsSpecializedUse(function) == true;
                if (isSpecialized == true)
                {
                    if (mSpecializedNames.TryAdd(spellNode(function)) == false)
                    {
                        return false;
                    }
                    isChanged = true;
                }
            }
        }
        return true;
    }

    /// True when the subtree at `node` has an `if constexpr` or calls a specialized name.
    [[nodiscard]] bool containsSpecializedUse(uint32 node) const noexcept
    {
        const uint32 last = getLastDescendant(node);
        for (uint32 i = node; i <= last && i < mTree.Nodes.GetSize(); ++i)
        {
            const SyntaxNode& syntax = getNode(i);
            if (syntax.Kind == SyntaxKind::IfStatement && syntax.IsConstexpr == true)
            {
                return true;
            }
            if (syntax.Kind == SyntaxKind::CallExpression && syntax.FirstChild != NO_NODE &&
                getKind(syntax.FirstChild) == SyntaxKind::Name &&
                isSpecializedName(spellNode(syntax.FirstChild)) == true)
            {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool isSpecializedName(std::string_view name) const noexcept
    {
        for (const std::string_view specialized : mSpecializedNames)
        {
            if (specialized == name)
            {
                return true;
            }
        }
        return false;
    }

    /// The last node of the subtree at `node`. The parser creates a subtree's nodes in one run, so
    /// the subtree is the index range from `node` to this.
    [[nodiscard]] uint32 getLastDescendant(uint32 node) const noexcept
    {
        uint32 last = node;
        uint32 current = node;
        while (current != NO_NODE)
        {
            last = current > last ? current : last;
            uint32 child = getNode(current).FirstChild;
            uint32 lastChild = NO_NODE;
            while (child != NO_NODE)
            {
                lastChild = child;
                child = getNode(child).NextSibling;
            }
            current = lastChild;
        }
        return last;
    }

    /// The specialization of `function` for `typeArguments`, created and queued on first use.
    [[nodiscard]] uint32
    requireSpecialization(uint32 node,
                          uint32 function,
                          const foundation::StaticArray<uint32, MAX_TEMPLATE_PARAMETERS>& typeArguments) noexcept
    {
        const Symbol& declared = mModel.Symbols[function];
        for (uint32 i = 0; i < declared.TypeParameterCount; ++i)
        {
            const TypeKind kind = getType(typeArguments[i]).Kind;
            if (kind == TypeKind::TypeParameter || kind == TypeKind::Error)
            {
                if (kind == TypeKind::TypeParameter)
                {
                    report(DiagnosticCode::InvalidConstraint,
                           node,
                           ComposeMessage("'",
                                          getSymbolName(function),
                                          "' is specialized per type; call it with concrete types"));
                }
                return NO_INDEX;
            }
        }
        for (uint32 index = 0; index < mModel.Specializations.GetSize(); ++index)
        {
            const Specialization& existing = mModel.Specializations[index];
            bool isSame = existing.Template == function;
            for (uint32 i = 0; i < declared.TypeParameterCount && isSame == true; ++i)
            {
                isSame = mModel.TypeArguments[existing.FirstTypeArgument + i] == typeArguments[i];
            }
            if (isSame == true)
            {
                return index;
            }
        }
        if (mModel.Specializations.GetSize() >= mOptions.SpecializationBudget &&
            mOptions.SpecializationBudget < MAX_SPECIALIZATIONS)
        {
            report(DiagnosticCode::SpecializationBudget,
                   node,
                   ComposeMessage("'",
                                  getSymbolName(function),
                                  "' needs specialization ",
                                  uint64{mModel.Specializations.GetSize() + 1},
                                  ", over the budget of ",
                                  uint64{mOptions.SpecializationBudget},
                                  "; raise budgets.specializations (at most ",
                                  uint64{MAX_SPECIALIZATIONS},
                                  ") or constrain it by interfaces only, which lowers to one Slang generic"));
            mIsFatal = true;
            return NO_INDEX;
        }
        if (mModel.Specializations.GetSize() >= MAX_SPECIALIZATIONS)
        {
            report(DiagnosticCode::CheckerLimit,
                   node,
                   ComposeMessage("more than ", uint64{MAX_SPECIALIZATIONS}, " template specializations"));
            mIsFatal = true;
            return NO_INDEX;
        }
        Specialization specialization;
        specialization.Template = function;
        specialization.FirstTypeArgument = static_cast<uint32>(mModel.TypeArguments.GetSize());
        specialization.FirstNode = declared.Declaration;
        specialization.NodeCount = getLastDescendant(declared.Declaration) - declared.Declaration + 1;
        for (uint32 i = 0; i < declared.TypeParameterCount; ++i)
        {
            if (mModel.TypeArguments.TryAdd(typeArguments[i]) == false)
            {
                mSink.ReportOutOfMemory();
                mIsFatal = true;
                return NO_INDEX;
            }
        }
        if (mModel.Specializations.TryAdd(specialization) == false)
        {
            mSink.ReportOutOfMemory();
            mIsFatal = true;
            return NO_INDEX;
        }
        return static_cast<uint32>(mModel.Specializations.GetSize() - 1);
    }

    /// Check each queued specialization; checking one may queue more.
    void checkSpecializations() noexcept
    {
        for (uint32 index = 0; index < mModel.Specializations.GetSize() && mIsFatal == false; ++index)
        {
            checkSpecialization(index);
        }
    }

    /// Copy `count` entries of `source` from `first` onto the end of `inoutTarget`.
    template <typename Element>
    [[nodiscard]] static bool
    appendRange(const Array<Element>& source, uint32 first, uint32 count, Array<Element>& inoutTarget) noexcept
    {
        if (inoutTarget.TryEnsureCapacity(inoutTarget.GetSize() + count) == false)
        {
            return false;
        }
        for (uint32 i = 0; i < count; ++i)
        {
            inoutTarget.Add(source[first + i]);
        }
        return true;
    }

    template <typename Element>
    static void restoreRange(const Array<Element>& saved, uint32 first, Array<Element>& inoutTarget) noexcept
    {
        for (uint32 i = 0; i < saved.GetSize(); ++i)
        {
            inoutTarget[first + i] = saved[i];
        }
    }

    template <typename Element>
    static void resetRange(uint32 first, uint32 count, const Element& value, Array<Element>& inoutTarget) noexcept
    {
        for (uint32 i = 0; i < count; ++i)
        {
            inoutTarget[first + i] = value;
        }
    }

    /// Check the template of specialization `index` with its type parameters bound to the
    /// specialization's types, storing the facts of its nodes in the Specialized* arrays and
    /// leaving the template's own facts unchanged.
    void checkSpecialization(uint32 index) noexcept
    {
        const Specialization specialization = mModel.Specializations[index];
        const uint32 first = specialization.FirstNode;
        const uint32 count = specialization.NodeCount;
        Array<uint32> savedTypes;
        Array<uint32> savedSymbols;
        Array<uint32> savedParameters;
        Array<CallKind> savedCallKinds;
        Array<IntegerConstant> savedConstants;
        Array<uint32> savedTypeArguments;
        if (appendRange(mModel.NodeTypes, first, count, savedTypes) == false ||
            appendRange(mModel.NodeSymbols, first, count, savedSymbols) == false ||
            appendRange(mModel.NodeParameters, first, count, savedParameters) == false ||
            appendRange(mModel.NodeCallKinds, first, count, savedCallKinds) == false ||
            appendRange(mModel.NodeIntegerConstants, first, count, savedConstants) == false ||
            appendRange(mModel.NodeTypeArguments, first, count, savedTypeArguments) == false)
        {
            mSink.ReportOutOfMemory();
            mIsFatal = true;
            return;
        }
        resetRange(first, count, NO_TYPE, mModel.NodeTypes);
        resetRange(first, count, NO_SYMBOL, mModel.NodeSymbols);
        resetRange(first, count, NO_SYMBOL, mModel.NodeParameters);
        resetRange(first, count, CallKind::None, mModel.NodeCallKinds);
        resetRange(first, count, IntegerConstant{}, mModel.NodeIntegerConstants);
        resetRange(first, count, NO_SYMBOL, mModel.NodeTypeArguments);
        const Symbol& declared = mModel.Symbols[specialization.Template];
        for (uint32 i = 0; i < declared.TypeParameterCount; ++i)
        {
            Binding binding;
            binding.Parameter = mModel.TypeParameters[declared.FirstTypeParameter + i];
            binding.Type = mModel.TypeArguments[specialization.FirstTypeArgument + i];
            if (mBindings.TryAdd(binding) == false || mTemplateParameters.TryAdd(binding.Parameter) == false)
            {
                mSink.ReportOutOfMemory();
                mIsFatal = true;
                return;
            }
        }
        mIsSpecializing = true;
        const uint32 function = checkFunctionSignature(first, NO_SYMBOL);
        if (function != NO_SYMBOL)
        {
            mModel.Specializations[index].Function = function;
            checkFunctionBody(first, function);
        }
        mIsSpecializing = false;
        mBindings.Clear();
        mTemplateParameters.Clear();
        mModel.Specializations[index].FirstFact = static_cast<uint32>(mModel.SpecializedNodeTypes.GetSize());
        if (appendRange(mModel.NodeTypes, first, count, mModel.SpecializedNodeTypes) == false ||
            appendRange(mModel.NodeSymbols, first, count, mModel.SpecializedNodeSymbols) == false ||
            appendRange(mModel.NodeParameters, first, count, mModel.SpecializedNodeParameters) == false ||
            appendRange(mModel.NodeCallKinds, first, count, mModel.SpecializedNodeCallKinds) == false ||
            appendRange(mModel.NodeIntegerConstants, first, count, mModel.SpecializedNodeIntegerConstants) == false ||
            appendRange(mModel.NodeTypeArguments, first, count, mModel.SpecializedNodeTypeArguments) == false)
        {
            mSink.ReportOutOfMemory();
            mIsFatal = true;
        }
        restoreRange(savedTypes, first, mModel.NodeTypes);
        restoreRange(savedSymbols, first, mModel.NodeSymbols);
        restoreRange(savedParameters, first, mModel.NodeParameters);
        restoreRange(savedCallKinds, first, mModel.NodeCallKinds);
        restoreRange(savedConstants, first, mModel.NodeIntegerConstants);
        restoreRange(savedTypeArguments, first, mModel.NodeTypeArguments);
    }

    /// True when some parameter of `function` has exactly type `type`.
    [[nodiscard]] bool isDeducible(uint32 function, uint32 type) const noexcept
    {
        const Symbol& declared = mModel.Symbols[function];
        for (uint32 i = 0; i < declared.MemberCount; ++i)
        {
            if (mModel.Symbols[mModel.Members[declared.FirstMember + i]].Type == type)
            {
                return true;
            }
        }
        return false;
    }

    /// `type` with the type parameters of `function` replaced by `typeArguments`.
    [[nodiscard]] uint32
    substitute(uint32 type,
               uint32 function,
               const foundation::StaticArray<uint32, MAX_TEMPLATE_PARAMETERS>& typeArguments) const noexcept
    {
        const Symbol& declared = mModel.Symbols[function];
        for (uint32 i = 0; i < declared.TypeParameterCount; ++i)
        {
            if (mModel.Symbols[mModel.TypeParameters[declared.FirstTypeParameter + i]].Type == type)
            {
                return typeArguments[i];
            }
        }
        return type;
    }

    /// True when two functions have equal parameter types, directions and return types.
    [[nodiscard]] bool haveSameSignature(uint32 left, uint32 right) const noexcept
    {
        return mModel.Symbols[left].Type == mModel.Symbols[right].Type && areSameParameters(left, right, true) == true;
    }

    /// Report every requirement that a struct's interfaces declare and the struct does not provide.
    void verifyConformances() noexcept
    {
        for (const Conformance& conformance : mModel.Conformances)
        {
            const SemanticType& shape = getType(conformance.Type);
            if (shape.Kind != TypeKind::Struct || mModel.Symbols[shape.Symbol].IsExtern == true)
            {
                // Slang checks extern structs; interfaces and parameters have no members to verify.
                continue;
            }
            verifyRequirements(shape.Symbol, conformance.Interface, conformance.Declaration);
            (void)visitInterfaces(mModel.Symbols[conformance.Interface].Type, [&](uint32 base) noexcept {
                verifyRequirements(shape.Symbol, base, conformance.Declaration);
                return false;
            });
        }
    }

    void verifyRequirements(uint32 structSymbol, uint32 interfaceSymbol, uint32 declaration) noexcept
    {
        const Symbol& interfaceDeclared = mModel.Symbols[interfaceSymbol];
        for (uint32 i = 0; i < interfaceDeclared.MemberCount; ++i)
        {
            const uint32 requirement = mModel.Members[interfaceDeclared.FirstMember + i];
            if (requirement == NO_SYMBOL)
            {
                continue;
            }
            const Symbol& required = mModel.Symbols[requirement];
            const std::string_view name = getSymbolName(requirement);
            bool isProvided = false;
            if (required.Kind == SymbolKind::Function)
            {
                for (uint32 candidate = findStructMember(structSymbol, name, SymbolKind::Function);
                     candidate != NO_SYMBOL && isProvided == false;
                     candidate = mNextOverloads[candidate])
                {
                    isProvided = haveSameSignature(candidate, requirement);
                }
            }
            else
            {
                const uint32 constant = findStructMember(structSymbol, name, SymbolKind::Variable);
                isProvided = constant != NO_SYMBOL && mModel.Symbols[constant].Type == required.Type;
            }
            if (isProvided == false)
            {
                report(DiagnosticCode::MissingRequirement,
                       declaration,
                       ComposeMessage("'",
                                      getSymbolName(structSymbol),
                                      "' does not provide '",
                                      name,
                                      "' as '",
                                      getSymbolName(interfaceSymbol),
                                      "' declares it"));
            }
        }
    }

    [[nodiscard]] uint32 failType(internal::TypeOutcome outcome, uint32 node) noexcept
    {
        if (outcome == internal::TypeOutcome::OutOfMemory)
        {
            mSink.ReportOutOfMemory();
        }
        else
        {
            report(DiagnosticCode::CheckerLimit,
                   node,
                   ComposeMessage("more than ", uint64{MAX_SEMANTIC_TYPES}, " types"));
        }
        mIsFatal = true;
        return TypeTable::ERROR_TYPE;
    }

    /// Resolve a Type node to a type index; reports unknown names.
    [[nodiscard]] uint32 resolveType(uint32 node) noexcept
    {
        if (node == NO_NODE || getKind(node) != SyntaxKind::Type)
        {
            return TypeTable::ERROR_TYPE;
        }
        const std::string_view name = spellNode(node);
        uint32 type = NO_TYPE;
        if (name == "void")
        {
            type = TypeTable::VOID_TYPE;
        }
        else
        {
            type = mTypes.FindBuiltin(name);
        }
        if (type == NO_TYPE)
        {
            const internal::ResourceSpelling* resourceOrNull = internal::FindResourceSpellingOrNull(name);
            if (resourceOrNull != nullptr)
            {
                type = resolveResourceType(node, *resourceOrNull);
                mModel.NodeTypes[node] = type;
                return type;
            }
        }
        if (type == NO_TYPE)
        {
            const uint32 parameter = findTemplateParameter(name);
            const uint32 bound = findBinding(parameter);
            if (bound != NO_TYPE)
            {
                mModel.NodeTypes[node] = bound;
                return bound;
            }
            const uint32 symbol = parameter != NO_SYMBOL ? parameter : mScopes.Find(name);
            const bool isNamedType =
                symbol != ScopeTable::UNBOUND &&
                (mModel.Symbols[symbol].Kind == SymbolKind::Struct || mModel.Symbols[symbol].Kind == SymbolKind::Enum ||
                 mModel.Symbols[symbol].Kind == SymbolKind::Interface ||
                 mModel.Symbols[symbol].Kind == SymbolKind::TypeParameter);
            if (isNamedType == true)
            {
                type = mModel.Symbols[symbol].Type;
                mModel.NodeSymbols[node] = symbol;
            }
        }
        if (type == NO_TYPE)
        {
            reportUnknownType(node, name);
            type = TypeTable::ERROR_TYPE;
        }
        if (firstChild(node) != NO_NODE && isError(type) == false && resolveSpaces(node, type) == false)
        {
            report(DiagnosticCode::InvalidSpace,
                   node,
                   ComposeMessage("'",
                                  name,
                                  "' cannot name a space. Use a numeric scalar or vector for one space, "
                                  "or a floating-point matrix for a transform"));
            type = TypeTable::ERROR_TYPE;
        }
        mModel.NodeTypes[node] = type;
        return type;
    }

    /// Declare `space Name;`.
    void checkSpace(uint32 node) noexcept
    {
        const uint32 symbol = createSymbol(SymbolKind::Space, getNode(node).Token, node);
        if (symbol != NO_SYMBOL)
        {
            (void)bindSymbol(symbol);
        }
    }

    /// @brief Resolve coordinate and transform annotations to the space
    /// symbols, recorded as the NodeSymbols of the argument Type nodes.
    /// @return False when `type` takes no spaces; true otherwise, after reporting bad arguments.
    [[nodiscard]] bool resolveSpaces(uint32 node, uint32 type) noexcept
    {
        const SemanticType& shape = getType(type);
        const bool isMatrix = shape.Kind == TypeKind::Matrix && internal::IsFloatScalar(shape.Scalar) == true;
        if (internal::IsCoordinateType(shape) == false && isMatrix == false)
        {
            return false;
        }
        uint32 count = 0;
        for (uint32 argument = firstChild(node); argument != NO_NODE; argument = nextSibling(argument))
        {
            ++count;
            const std::string_view spaceName = getKind(argument) == SyntaxKind::Type ? spellNode(argument) : "";
            const uint32 symbol = spaceName.empty() == true ? ScopeTable::UNBOUND : mScopes.Find(spaceName);
            if (symbol == ScopeTable::UNBOUND || mModel.Symbols[symbol].Kind != SymbolKind::Space ||
                firstChild(argument) != NO_NODE)
            {
                report(DiagnosticCode::InvalidSpace,
                       argument,
                       spaceName.empty() == true
                           ? ComposeMessage("a space argument is a space name, as in float32x3<World>")
                           : ComposeMessage("'",
                                            spaceName,
                                            "' is not a space; declare it at the top level with 'space ",
                                            spaceName,
                                            ";'"));
                continue;
            }
            mModel.NodeSymbols[argument] = symbol;
        }
        const uint32 expected = isMatrix == true ? 2 : 1;
        if (count != expected)
        {
            report(DiagnosticCode::InvalidSpace,
                   node,
                   isMatrix == true ? ComposeMessage("a matrix names its source and destination spaces, as in "
                                                     "float32x4x4<World, Clip>")
                                    : ComposeMessage("a numeric scalar or vector names one space, as in "
                                                     "float32<World> or uint32x2<Pixel>"));
        }
        return true;
    }

    /// @brief The resource type `node` spells, such as `Texture2D<float32x4>`.
    ///
    /// Textures hold 32-bit numeric scalars or vectors, constant buffers hold a struct, and
    /// structured buffers hold any value type without `bool` (docs/architecture/shading-language.md).
    [[nodiscard]] uint32 resolveResourceType(uint32 node, const internal::ResourceSpelling& spelling) noexcept
    {
        const uint32 argument = firstChild(node);
        const bool hasOneArgument = argument != NO_NODE && nextSibling(argument) == NO_NODE;
        if (spelling.HasElement != hasOneArgument || (argument != NO_NODE && getKind(argument) != SyntaxKind::Type))
        {
            report(DiagnosticCode::UnknownType,
                   node,
                   spelling.HasElement == true
                       ? ComposeMessage("'", spelling.Name, "' takes one element type, as in ", spelling.Name, "<T>")
                       : ComposeMessage("'", spelling.Name, "' takes no type arguments"));
            return TypeTable::ERROR_TYPE;
        }
        uint32 element = NO_TYPE;
        if (argument != NO_NODE)
        {
            element = resolveType(argument);
            if (isError(element) == true)
            {
                return TypeTable::ERROR_TYPE;
            }
            const SemanticType& shape = getType(element);
            bool isValid = false;
            std::string_view requirement;
            switch (spelling.Kind)
            {
                case ResourceKind::Texture2D:
                case ResourceKind::Texture3D:
                case ResourceKind::TextureCube:
                case ResourceKind::Texture2DArray:
                case ResourceKind::RWTexture2D:
                    isValid = (shape.Kind == TypeKind::Scalar || shape.Kind == TypeKind::Vector) &&
                              (shape.Scalar == ScalarKind::Float32 || shape.Scalar == ScalarKind::Int32 ||
                               shape.Scalar == ScalarKind::Uint32);
                    requirement = "a float32, int32 or uint32 scalar or vector";
                    break;
                case ResourceKind::ConstantBuffer:
                    isValid = shape.Kind == TypeKind::Struct && isOpaque(element) == false &&
                              containsNonStorageValue(element) == false;
                    requirement = "a struct without bool or resource fields";
                    break;
                case ResourceKind::StructuredBuffer:
                case ResourceKind::RWStructuredBuffer:
                    isValid = shape.Kind != TypeKind::Interface && shape.Kind != TypeKind::TypeParameter &&
                              shape.Kind != TypeKind::Resource && shape.Kind != TypeKind::Void &&
                              isOpaque(element) == false && containsNonStorageValue(element) == false;
                    requirement = "a value type without bool or resources";
                    break;
                case ResourceKind::Sampler:
                case ResourceKind::ComparisonSampler:
                case ResourceKind::DepthTexture2D:
                    break;
            }
            if (isValid == false)
            {
                const TypeNameText found = nameOf(element);
                report(DiagnosticCode::TypeMismatch,
                       argument,
                       ComposeMessage("the element of ",
                                      spelling.Name,
                                      " is ",
                                      requirement,
                                      ", not ",
                                      found.GetView(),
                                      "; bool has no buffer layout, use uint32"));
                return TypeTable::ERROR_TYPE;
            }
        }
        uint32 type = NO_TYPE;
        const internal::TypeOutcome outcome = mTypes.TryGetResource(spelling.Kind, element, type);
        if (outcome != internal::TypeOutcome::Ok)
        {
            return failType(outcome, node);
        }
        return type;
    }

    /// True when `type` contains a boolean or resource handle, neither of which has a storage layout.
    [[nodiscard]] bool containsNonStorageValue(uint32 type) const noexcept
    {
        const SemanticType& shape = getType(type);
        switch (shape.Kind)
        {
            case TypeKind::Scalar:
            case TypeKind::Vector:
            case TypeKind::Matrix:
                return shape.Scalar == ScalarKind::Bool;
            case TypeKind::Resource:
                return true;
            case TypeKind::Array:
                return containsNonStorageValue(shape.Element);
            case TypeKind::Struct: {
                const Symbol& declared = mModel.Symbols[shape.Symbol];
                for (uint32 i = 0; i < declared.MemberCount; ++i)
                {
                    const Symbol& member = mModel.Symbols[mModel.Members[declared.FirstMember + i]];
                    if (member.Kind == SymbolKind::Field && containsNonStorageValue(member.Type) == true)
                    {
                        return true;
                    }
                }
                return false;
            }
            default:
                return false;
        }
    }

    [[nodiscard]] bool isResource(uint32 type) const noexcept
    {
        return type != NO_TYPE && type < mModel.Types.GetSize() && getType(type).Kind == TypeKind::Resource;
    }

    [[nodiscard]] bool isBindingArray(uint32 type) const noexcept
    {
        return type != NO_TYPE && getType(type).Kind == TypeKind::Array && isResource(getType(type).Element) == true;
    }

    /// Report `what` and return the error type when `type` is a resource; resources are handles
    /// declared at top level, not values.
    [[nodiscard]] uint32 rejectResourceValue(uint32 type, uint32 node, std::string_view what) noexcept
    {
        if (isResource(type) == false)
        {
            return type;
        }
        report(DiagnosticCode::TypeMismatch,
               node,
               ComposeMessage(what,
                              " cannot be a resource; declare resources at top level and pass them as 'in' "
                              "parameters"));
        return TypeTable::ERROR_TYPE;
    }

    /// Apply the ArraySize children that follow `child` to `element`, outermost first.
    [[nodiscard]] uint32 applyArraySizes(uint32 element,
                                         uint32 child,
                                         bool canDeclareBindingArray = false,
                                         bool canInferArrayLength = false) noexcept
    {
        foundation::StaticArray<uint32, MAX_SYNTAX_DEPTH> counts{};
        usize dimensionCount = 0;
        const uint32 firstSize = child;
        const bool isResourceElement = isResource(element);
        for (; child != NO_NODE && getKind(child) == SyntaxKind::ArraySize; child = nextSibling(child))
        {
            const uint32 size = firstChild(child);
            uint32 count = 0;
            if (size != NO_NODE && getKind(size) == SyntaxKind::NumberLiteral)
            {
                report(DiagnosticCode::ArraySizeLiteral,
                       size,
                       ComposeMessage("name the array size with a static const instead of the literal '",
                                      spellNode(size),
                                      "'"));
                element = TypeTable::ERROR_TYPE;
            }
            else if (size == NO_NODE)
            {
                const uint32 next = nextSibling(child);
                if (canInferArrayLength == false || child != firstSize ||
                    (next != NO_NODE && getKind(next) == SyntaxKind::ArraySize))
                {
                    report(DiagnosticCode::InvalidArraySize,
                           child,
                           ComposeMessage("write a named array size. An omitted size is valid only on a "
                                          "one-dimensional 'in' parameter declared in 'extern slang'"));
                    return TypeTable::ERROR_TYPE;
                }
            }
            else
            {
                if (isResourceElement == true && getKind(size) != SyntaxKind::Name)
                {
                    report(DiagnosticCode::NotConstant,
                           size,
                           ComposeMessage("name the binding array size with a static const"));
                    return TypeTable::ERROR_TYPE;
                }
                (void)checkExpression(size, NO_TYPE);
                const IntegerConstant value = mModel.NodeIntegerConstants[size];
                const SemanticType& sizeType = getType(mModel.NodeTypes[size]);
                const bool isInteger =
                    sizeType.Kind == TypeKind::UntypedInteger ||
                    (sizeType.Kind == TypeKind::Scalar && internal::IsIntegerScalar(sizeType.Scalar));
                if (isError(mModel.NodeTypes[size]) == true)
                {
                    element = TypeTable::ERROR_TYPE;
                }
                else if (isInteger == false || value.IsKnown == false)
                {
                    report(DiagnosticCode::NotConstant,
                           size,
                           ComposeMessage("an array size must be an integer constant"));
                    element = TypeTable::ERROR_TYPE;
                }
                else if (value.Value <= 0 || value.Value > static_cast<int64>(MAX_ARRAY_LENGTH))
                {
                    report(DiagnosticCode::InvalidArraySize,
                           size,
                           ComposeMessage("an array size must be 1 to ", uint64{MAX_ARRAY_LENGTH}));
                    element = TypeTable::ERROR_TYPE;
                }
                else
                {
                    count = static_cast<uint32>(value.Value);
                }
            }
            if (dimensionCount < counts.GetSize())
            {
                counts[dimensionCount] = count;
                ++dimensionCount;
            }
        }
        if (isError(element) == true)
        {
            return TypeTable::ERROR_TYPE;
        }
        if (dimensionCount > 0 && isResourceElement == true)
        {
            if (canDeclareBindingArray == false || dimensionCount != 1)
            {
                report(DiagnosticCode::TypeMismatch,
                       firstSize,
                       ComposeMessage("declare binding arrays as one-dimensional top-level LUSL resources"));
                return TypeTable::ERROR_TYPE;
            }
            const ResourceKind kind = getType(element).Resource;
            if (internal::GetTextureSampleWidth(kind) == 0 && kind != ResourceKind::Sampler)
            {
                report(DiagnosticCode::TypeMismatch,
                       firstSize,
                       ComposeMessage("use a sampled color texture or SamplerState for a binding array"));
                return TypeTable::ERROR_TYPE;
            }
        }
        uint32 type = element;
        for (usize i = dimensionCount; i > 0; --i)
        {
            uint32 array = NO_TYPE;
            const internal::TypeOutcome outcome = mTypes.TryGetArray(type, counts[i - 1], array);
            if (outcome != internal::TypeOutcome::Ok)
            {
                return failType(outcome, child == NO_NODE ? 0 : child);
            }
            type = array;
        }
        return type;
    }

    // ----- Declarations --------------------------------------------------------------------------

    void checkDeclaration(uint32 node, bool isMember) noexcept
    {
        switch (getKind(node))
        {
            case SyntaxKind::VariableDeclaration:
                checkGlobalVariable(node);
                return;
            case SyntaxKind::FunctionDeclaration:
                checkFunction(node, NO_SYMBOL);
                return;
            case SyntaxKind::StructDeclaration:
                checkStruct(node);
                return;
            case SyntaxKind::EnumDeclaration:
                checkEnum(node);
                return;
            case SyntaxKind::ExternSlangBlock:
                checkExternBlock(node);
                return;
            case SyntaxKind::StaticAssert:
                checkStaticAssert(node);
                return;
            case SyntaxKind::SpaceDeclaration:
                checkSpace(node);
                return;
            case SyntaxKind::InterfaceDeclaration:
                checkInterface(node);
                return;
            case SyntaxKind::ExtensionDeclaration:
                checkExtension(node);
                return;
            case SyntaxKind::TemplateDeclaration:
                checkTemplate(node);
                return;
            case SyntaxKind::ConceptDeclaration:
                checkConcept(node);
                return;
            default:
                (void)isMember;
                return;
        }
    }

    void checkExternBlock(uint32 node) noexcept
    {
        const bool wasInExtern = mIsInExtern;
        mIsInExtern = true;
        for (uint32 child = firstChild(node); child != NO_NODE && mIsFatal == false; child = nextSibling(child))
        {
            checkDeclaration(child, false);
        }
        mIsInExtern = wasInExtern;
    }

    void rejectAttributes(uint32 node, std::string_view what) noexcept
    {
        for (uint32 child = firstChild(node); child != NO_NODE && getKind(child) == SyntaxKind::Attribute;
             child = nextSibling(child))
        {
            report(DiagnosticCode::InvalidAttribute,
                   child,
                   ComposeMessage("'", spellNode(child), "' does not apply to ", what));
        }
    }

    void checkGlobalVariable(uint32 node) noexcept
    {
        const SyntaxNode& syntax = getNode(node);
        const bool isStaticConstant = syntax.IsStatic == true && syntax.IsConst == true;
        const bool isResourceDeclaration =
            internal::FindResourceSpellingOrNull(spellNode(skipAttributes(firstChild(node)))) != nullptr;
        if (isStaticConstant == false && syntax.IsGroupshared == false && mIsInExtern == false &&
            isResourceDeclaration == false)
        {
            report(DiagnosticCode::InvalidTopLevelVariable,
                   node,
                   ComposeMessage("top-level variables are 'static const', 'groupshared' or resources such as "
                                  "Texture2D<float32x4>; other values come from bindings or 'extern slang'"));
        }
        checkVariable(node, true);
    }

    /// Give resource variable `symbol` the next binding slot.
    void assignSlot(uint32 symbol, uint32 node) noexcept
    {
        const SemanticType& shape = getType(getSymbol(symbol).Type);
        const uint32 count = shape.Kind == TypeKind::Array ? shape.Count : 1;
        if (count > MAX_BINDINGS - mNextBindingSlot)
        {
            report(DiagnosticCode::CheckerLimit,
                   node,
                   ComposeMessage("resource bindings reserve more than ",
                                  uint64{MAX_BINDINGS},
                                  " slots; reduce the array sizes or remove bindings"));
            return;
        }
        if (mModel.Bindings.TryAdd(symbol) == false)
        {
            mSink.ReportOutOfMemory();
            mIsFatal = true;
            return;
        }
        getSymbol(symbol).Slot = mNextBindingSlot;
        mNextBindingSlot += count;
    }

    /// Check a variable declaration and bind its name in the current scope.
    void checkVariable(uint32 node, bool isGlobal) noexcept
    {
        const SyntaxNode& syntax = getNode(node);
        rejectAttributes(node, "variables");
        const uint32 typeNode = skipAttributes(firstChild(node));
        uint32 type = rejectInterfaceValue(
            applyArraySizes(resolveType(typeNode), nextSibling(typeNode), isGlobal == true && mIsInExtern == false),
            typeNode);
        uint32 initializer = nextSibling(typeNode);
        while (initializer != NO_NODE && getKind(initializer) == SyntaxKind::ArraySize)
        {
            initializer = nextSibling(initializer);
        }
        if (type == TypeTable::VOID_TYPE)
        {
            report(DiagnosticCode::UnknownType, node, ComposeMessage("a variable cannot be void"));
            type = TypeTable::ERROR_TYPE;
        }
        const bool isResourceVariable = isResource(type) == true || isBindingArray(type) == true;
        if (isResourceVariable == true && isGlobal == false)
        {
            report(DiagnosticCode::TypeMismatch,
                   node,
                   ComposeMessage("resources are declared at top level, where they become bindings; pass them "
                                  "to functions as 'in' parameters"));
            type = TypeTable::ERROR_TYPE;
        }
        else if (isResourceVariable == true &&
                 (syntax.IsStatic == true || syntax.IsConst == true || syntax.IsGroupshared == true))
        {
            report(DiagnosticCode::InvalidTopLevelVariable,
                   node,
                   ComposeMessage("a resource binding takes no 'static', 'const' or 'groupshared'"));
        }
        if (isResourceVariable == true && initializer != NO_NODE)
        {
            report(DiagnosticCode::InvalidInitializer,
                   initializer,
                   ComposeMessage("a resource binding takes no initializer; the host binds it to its slot"));
            initializer = NO_NODE;
        }
        if (syntax.IsGroupshared == true && isGlobal == false)
        {
            report(DiagnosticCode::InvalidTopLevelVariable,
                   node,
                   ComposeMessage("'groupshared' variables are declared at top level"));
        }
        const bool isConstant = syntax.IsConst == true;
        if (initializer == NO_NODE && isConstant == true && mIsInExtern == false)
        {
            report(DiagnosticCode::NotConstant, node, ComposeMessage("a const variable needs an initializer"));
        }
        if (initializer != NO_NODE && mIsInExtern == true)
        {
            report(DiagnosticCode::InvalidInitializer,
                   initializer,
                   ComposeMessage("'extern slang' declarations take no initializer; the Slang file defines it"));
            initializer = NO_NODE;
        }
        // A function-local `const` binds any value read-only; `static const` and top-level constants are
        // compile-time (docs/architecture/shading-language.md#runtime-const-locals).
        const bool isCompileTimeOnly = isGlobal == true || syntax.IsStatic == true;
        bool isRuntimeConstant = false;
        IntegerConstant value;
        if (initializer != NO_NODE && getKind(initializer) == SyntaxKind::VoidInitializer && isConstant == true)
        {
            report(DiagnosticCode::InvalidInitializer,
                   initializer,
                   ComposeMessage("a const variable needs a value; '= void' leaves it unset"));
        }
        else if (initializer != NO_NODE && getKind(initializer) != SyntaxKind::VoidInitializer)
        {
            (void)checkExpression(initializer, type);
            (void)coerce(initializer, type, true);
            const bool isConstantInitializer = isConstantExpression(initializer);
            if (isConstant == true && isConstantInitializer == false && isCompileTimeOnly == true)
            {
                report(DiagnosticCode::NotConstant,
                       initializer,
                       isGlobal == true
                           ? ComposeMessage("a 'static const' variable needs a constant initializer")
                           : ComposeMessage("a 'static const' variable needs a constant initializer; drop 'static' "
                                            "to bind a runtime value read-only"));
            }
            isRuntimeConstant = isConstant == true && isConstantInitializer == false;
            if (isRuntimeConstant == false)
            {
                value = mModel.NodeIntegerConstants[initializer];
            }
        }
        const uint32 symbol = createSymbol(SymbolKind::Variable, syntax.Token, node);
        if (symbol == NO_SYMBOL)
        {
            return;
        }
        Symbol& declared = getSymbol(symbol);
        declared.Type = type;
        declared.IsConstant = isConstant;
        declared.IsRuntimeConstant = isRuntimeConstant;
        declared.IsGroupshared = syntax.IsGroupshared;
        if (isResourceVariable == true && isGlobal == true && mIsInExtern == false && mIsSpecializing == false)
        {
            assignSlot(symbol, node);
        }
        if (isConstant == true && value.IsKnown == true)
        {
            declared.HasIntegerValue = true;
            declared.IntegerValue = value.Value;
        }
        mModel.NodeTypes[node] = type;
        (void)bindSymbol(symbol);
    }

    void checkStaticAssert(uint32 node) noexcept
    {
        const uint32 condition = firstChild(node);
        const uint32 message = condition == NO_NODE ? NO_NODE : nextSibling(condition);
        if (condition == NO_NODE)
        {
            return;
        }
        const uint32 type = checkExpression(condition, NO_TYPE);
        if (isError(type) == true)
        {
            return;
        }
        const IntegerConstant value = mModel.NodeIntegerConstants[condition];
        if (isBoolScalar(type) == false || value.IsKnown == false)
        {
            report(DiagnosticCode::NotConstant,
                   condition,
                   ComposeMessage("static_assert needs a constant bool condition"));
            return;
        }
        if (value.Value == 0)
        {
            const std::string_view text = message == NO_NODE ? std::string_view{} : spellNode(message);
            report(DiagnosticCode::StaticAssertFailed, condition, ComposeMessage("static_assert failed: ", text));
        }
    }

    void checkEnum(uint32 node) noexcept
    {
        rejectAttributes(node, "enums");
        const uint32 underlyingNode = firstChild(node);
        const uint32 underlying = resolveType(underlyingNode);
        ScalarKind kind = ScalarKind::Int32;
        if (isError(underlying) == false)
        {
            if (getType(underlying).Kind != TypeKind::Scalar ||
                internal::IsIntegerScalar(getType(underlying).Scalar) == false)
            {
                report(DiagnosticCode::TypeMismatch,
                       underlyingNode,
                       ComposeMessage("an enum's underlying type is an integer scalar"));
            }
            else
            {
                kind = getType(underlying).Scalar;
            }
        }
        const uint32 symbol = createSymbol(SymbolKind::Enum, getNode(node).Token, node);
        if (symbol == NO_SYMBOL)
        {
            return;
        }
        uint32 type = NO_TYPE;
        const internal::TypeOutcome outcome = mTypes.TryGetNamed(TypeKind::Enum, kind, symbol, type);
        if (outcome != internal::TypeOutcome::Ok)
        {
            (void)failType(outcome, node);
            return;
        }
        getSymbol(symbol).Type = type;
        mModel.NodeTypes[node] = type;
        if (bindSymbol(symbol) == false)
        {
            return;
        }
        getSymbol(symbol).FirstMember = static_cast<uint32>(mModel.Members.GetSize());
        int64 next = 0;
        int64 minimum = 0;
        int64 maximum = 0;
        (void)GetIntegerRange(kind, minimum, maximum);
        for (uint32 child = nextSibling(underlyingNode); child != NO_NODE && mIsFatal == false;
             child = nextSibling(child))
        {
            const uint32 value = firstChild(child);
            if (value != NO_NODE)
            {
                (void)checkExpression(value, NO_TYPE);
                const IntegerConstant constant = mModel.NodeIntegerConstants[value];
                if (constant.IsKnown == false || isUntyped(mModel.NodeTypes[value]) == false)
                {
                    report(DiagnosticCode::NotConstant,
                           value,
                           ComposeMessage("an enumerator value is an integer literal or constant expression"));
                }
                else
                {
                    next = constant.Value;
                }
            }
            if (next < minimum || next > maximum)
            {
                report(DiagnosticCode::ConstantOutOfRange,
                       child,
                       ComposeMessage("the enumerator value does not fit ", internal::GetScalarName(kind)));
            }
            for (uint32 i = 0; i < getSymbol(symbol).MemberCount; ++i)
            {
                const uint32 previous = mModel.Members[getSymbol(symbol).FirstMember + i];
                if (getSymbolName(previous) == spellNode(child))
                {
                    report(DiagnosticCode::Redeclaration,
                           child,
                           ComposeMessage("'", spellNode(child), "' is already an enumerator of this enum"));
                }
            }
            const uint32 enumerator = createSymbol(SymbolKind::Enumerator, getNode(child).Token, child);
            if (enumerator == NO_SYMBOL || addMember(enumerator) == false)
            {
                return;
            }
            Symbol& declared = getSymbol(enumerator);
            declared.Type = type;
            declared.Parent = symbol;
            declared.IsConstant = true;
            declared.HasIntegerValue = true;
            declared.IntegerValue = next;
            ++getSymbol(symbol).MemberCount;
            mModel.NodeTypes[child] = type;
            next = next < INT64_MAXIMUM ? next + 1 : next;
        }
    }

    void checkStruct(uint32 node) noexcept
    {
        rejectAttributes(node, "structs");
        const SyntaxNode& syntax = getNode(node);
        const bool isOpaqueDeclaration = spell(syntax.Token + 1) == ";";
        if (isOpaqueDeclaration == true && mIsInExtern == false)
        {
            report(DiagnosticCode::InvalidInitializer,
                   node,
                   ComposeMessage("a struct without a body declares an opaque 'extern slang' type"));
        }
        const uint32 symbol = createSymbol(SymbolKind::Struct, syntax.Token, node);
        if (symbol == NO_SYMBOL)
        {
            return;
        }
        uint32 type = NO_TYPE;
        const internal::TypeOutcome outcome = mTypes.TryGetNamed(TypeKind::Struct, ScalarKind::Bool, symbol, type);
        if (outcome != internal::TypeOutcome::Ok)
        {
            (void)failType(outcome, node);
            return;
        }
        getSymbol(symbol).Type = type;
        getSymbol(symbol).IsOpaque = isOpaqueDeclaration;
        mModel.NodeTypes[node] = type;
        if (bindSymbol(symbol) == false)
        {
            return;
        }
        checkBaseList(node, type);
        // Pass 1: fields and constants, so methods can read them; the struct is incomplete until it
        // ends. Pass 2: method signatures, so any method may call any other. Pass 3: method bodies.
        mIncompleteStruct = symbol;
        getSymbol(symbol).FirstMember = static_cast<uint32>(mModel.Members.GetSize());
        checkMembers(symbol, node, false);
    }

    [[nodiscard]] uint32 findMember(uint32 structSymbol, std::string_view name, SymbolKind kind) const noexcept
    {
        const Symbol& declared = mModel.Symbols[structSymbol];
        for (uint32 i = 0; i < declared.MemberCount; ++i)
        {
            const uint32 member = mModel.Members[declared.FirstMember + i];
            if (member != NO_SYMBOL && mModel.Symbols[member].Kind == kind && getSymbolName(member) == name)
            {
                return member;
            }
        }
        return NO_SYMBOL;
    }

    /// The stage value a field semantic names: `: ClipPosition` on a float32x4, `: Depth` on a
    /// float32.
    [[nodiscard]] StageValue checkFieldSemantic(uint32 semantic, uint32 type) noexcept
    {
        const std::string_view name = spellNode(semantic);
        StageValue value = StageValue::None;
        uint32 expected = NO_TYPE;
        constexpr uint32 POSITION_COMPONENTS = 4;
        if (name == "ClipPosition")
        {
            value = StageValue::ClipPosition;
            expected = mTypes.GetVector(ScalarKind::Float32, POSITION_COMPONENTS);
        }
        else if (name == "Depth")
        {
            value = StageValue::Depth;
            expected = mTypes.GetScalar(ScalarKind::Float32);
        }
        else
        {
            report(DiagnosticCode::InvalidSemantic,
                   semantic,
                   ComposeMessage("'",
                                  name,
                                  "' is not a field semantic; fields take ': ClipPosition' or ': Depth', and other "
                                  "locations are assigned in field order"));
            return StageValue::None;
        }
        if (isError(type) == false && type != expected)
        {
            const TypeNameText expectedName = nameOf(expected);
            report(DiagnosticCode::InvalidSemantic,
                   semantic,
                   ComposeMessage("': ", name, "' is a ", expectedName.GetView(), " field"));
            return StageValue::None;
        }
        return value;
    }

    void checkField(uint32 structSymbol, uint32 node) noexcept
    {
        const SyntaxNode& syntax = getNode(node);
        rejectAttributes(node, "fields");
        if (syntax.IsStatic == true || syntax.IsConst == true || syntax.IsGroupshared == true)
        {
            report(
                DiagnosticCode::UnsupportedConstruct,
                node,
                ComposeMessage("struct fields take no 'static', 'const' or 'groupshared'; write 'static const' for a "
                               "constant member"));
        }
        const uint32 typeNode = firstChild(node);
        uint32 type = rejectInterfaceValue(applyArraySizes(resolveType(typeNode), nextSibling(typeNode)), typeNode);
        if (isResource(type) == true)
        {
            const ResourceKind resource = getType(type).Resource;
            const bool isStructuredBuffer =
                resource == ResourceKind::StructuredBuffer || resource == ResourceKind::RWStructuredBuffer;
            if (mIsInExtern == false || isStructuredBuffer == false)
            {
                type = rejectResourceValue(type, typeNode, "a struct field");
            }
        }
        if (isError(type) == false && getType(type).Kind == TypeKind::Struct &&
            getType(type).Symbol == mIncompleteStruct)
        {
            report(DiagnosticCode::TypeMismatch, typeNode, ComposeMessage("a struct cannot contain itself"));
            type = TypeTable::ERROR_TYPE;
        }
        uint32 initializer = nextSibling(typeNode);
        while (initializer != NO_NODE && getKind(initializer) == SyntaxKind::ArraySize)
        {
            initializer = nextSibling(initializer);
        }
        StageValue value = StageValue::None;
        if (initializer != NO_NODE && getKind(initializer) == SyntaxKind::Semantic)
        {
            value = checkFieldSemantic(initializer, type);
            initializer = nextSibling(initializer);
        }
        if (initializer != NO_NODE)
        {
            if (getKind(initializer) == SyntaxKind::VoidInitializer)
            {
                report(DiagnosticCode::InvalidInitializer, initializer, ComposeMessage("fields cannot be '= void'"));
            }
            else
            {
                (void)checkExpression(initializer, type);
                (void)coerce(initializer, type, true);
                if (isConstantExpression(initializer) == false)
                {
                    report(DiagnosticCode::NotConstant,
                           initializer,
                           ComposeMessage("a field default must be a constant expression"));
                }
            }
        }
        if (findMember(structSymbol, spell(syntax.Token), SymbolKind::Field) != NO_SYMBOL)
        {
            report(DiagnosticCode::Redeclaration,
                   node,
                   ComposeMessage("'", spell(syntax.Token), "' is already a field of this struct"));
        }
        const uint32 field = createSymbol(SymbolKind::Field, syntax.Token, node);
        if (field == NO_SYMBOL || addMember(field) == false)
        {
            return;
        }
        getSymbol(field).Type = type;
        getSymbol(field).Parent = structSymbol;
        getSymbol(field).HasDefault = initializer != NO_NODE;
        getSymbol(field).Value = value;
        ++getSymbol(structSymbol).MemberCount;
        mModel.NodeTypes[node] = type;
    }

    // ----- Functions -----------------------------------------------------------------------------

    struct Signature final
    {
        uint32 ReturnType = NO_TYPE;
        bool IsEntry = false;
        bool IsMutating = false;
        EntryStage Stage = EntryStage::None;
    };

    [[nodiscard]] Signature checkFunctionAttributes(uint32 node, uint32 structSymbol) noexcept
    {
        Signature signature;
        bool hasThreads = false;
        for (uint32 attribute = firstChild(node); attribute != NO_NODE && getKind(attribute) == SyntaxKind::Attribute;
             attribute = nextSibling(attribute))
        {
            const std::string_view name = spellNode(attribute);
            uint32 argumentCount = 0;
            for (uint32 argument = firstChild(attribute); argument != NO_NODE; argument = nextSibling(argument))
            {
                ++argumentCount;
            }
            if (name == "stage")
            {
                const uint32 argument = firstChild(attribute);
                const std::string_view stage = argumentCount == 1 && getKind(argument) == SyntaxKind::Name
                                                   ? spellNode(argument)
                                                   : std::string_view{};
                if (stage == "compute")
                {
                    signature.Stage = EntryStage::Compute;
                }
                else if (stage == "vertex")
                {
                    signature.Stage = EntryStage::Vertex;
                }
                else if (stage == "fragment")
                {
                    signature.Stage = EntryStage::Fragment;
                }
                else
                {
                    report(DiagnosticCode::InvalidAttribute,
                           attribute,
                           ComposeMessage("entry points are '[stage(compute)]', '[stage(vertex)]' or "
                                          "'[stage(fragment)]'"));
                }
                signature.IsEntry = true;
            }
            else if (name == "threads")
            {
                hasThreads = true;
                bool isValid = argumentCount == THREAD_GROUP_DIMENSIONS;
                for (uint32 argument = firstChild(attribute); argument != NO_NODE; argument = nextSibling(argument))
                {
                    (void)checkExpression(argument, NO_TYPE);
                    const IntegerConstant value = mModel.NodeIntegerConstants[argument];
                    isValid = isValid == true && value.IsKnown == true && value.Value > 0;
                }
                if (isValid == false)
                {
                    report(DiagnosticCode::InvalidAttribute,
                           attribute,
                           ComposeMessage("'[threads(x, y, z)]' takes three positive integer constants"));
                }
            }
            else if (name == "mutating")
            {
                signature.IsMutating = true;
                if (structSymbol == NO_SYMBOL || argumentCount != 0)
                {
                    report(DiagnosticCode::InvalidAttribute,
                           attribute,
                           ComposeMessage("'[mutating]' takes no arguments and applies to struct methods"));
                }
            }
            else if ((name == "noinline" || name == "forceinline") && argumentCount == 0)
            {
                continue;
            }
            else
            {
                report(DiagnosticCode::InvalidAttribute,
                       attribute,
                       ComposeMessage("'", name, "' is not a function attribute"));
            }
        }
        const bool isCompute = signature.Stage == EntryStage::Compute;
        if (isCompute != hasThreads && (signature.Stage == EntryStage::None || isCompute == true))
        {
            report(DiagnosticCode::InvalidAttribute,
                   node,
                   ComposeMessage("compute entry points need both '[stage(compute)]' and '[threads(x, y, z)]'"));
        }
        else if (hasThreads == true && isCompute == false)
        {
            report(DiagnosticCode::InvalidAttribute,
                   node,
                   ComposeMessage("'[threads(x, y, z)]' applies to compute entry points only"));
        }
        return signature;
    }

    /// @brief The direction a caller sees for `parameter`: an unmarked parameter is `in`.
    ///
    /// Parameter `const` and the choice between writing `in` and leaving it implied are spellings of
    /// the definition, not of the signature, so overloads, redeclarations and interface conformance
    /// compare this direction (docs/architecture/shading-language.md#const-parameters).
    [[nodiscard]] static ParameterDirection getCallDirection(const Symbol& parameter) noexcept
    {
        return parameter.Direction == ParameterDirection::Unmarked ? ParameterDirection::In : parameter.Direction;
    }

    /// True when two functions take the same parameter types; with `isDirectionCompared`, also
    /// the same directions as callers see them.
    [[nodiscard]] bool areSameParameters(uint32 left, uint32 right, bool isDirectionCompared) const noexcept
    {
        const Symbol& a = mModel.Symbols[left];
        const Symbol& b = mModel.Symbols[right];
        if (a.MemberCount != b.MemberCount)
        {
            return false;
        }
        for (uint32 i = 0; i < a.MemberCount; ++i)
        {
            const Symbol& p = mModel.Symbols[mModel.Members[a.FirstMember + i]];
            const Symbol& q = mModel.Symbols[mModel.Members[b.FirstMember + i]];
            if (p.Type != q.Type || (isDirectionCompared == true && getCallDirection(p) != getCallDirection(q)))
            {
                return false;
            }
        }
        return true;
    }

    /// Check a function's signature and register it; returns its symbol, or NO_SYMBOL when it does
    /// not register (a redeclaration).
    [[nodiscard]] uint32 checkFunctionSignature(uint32 node, uint32 structSymbol) noexcept
    {
        const SyntaxNode& syntax = getNode(node);
        const Signature signature = checkFunctionAttributes(node, structSymbol);
        const uint32 returnNode = skipAttributes(firstChild(node));
        const uint32 returnType = rejectResourceValue(rejectInterfaceValue(resolveType(returnNode), returnNode),
                                                      returnNode,
                                                      "a return value");
        const uint32 symbol = createSymbol(SymbolKind::Function, syntax.Token, node);
        if (symbol == NO_SYMBOL)
        {
            return NO_SYMBOL;
        }
        getSymbol(symbol).Type = returnType;
        getSymbol(symbol).Parent = structSymbol;
        getSymbol(symbol).IsMutating = signature.IsMutating;
        getSymbol(symbol).Stage = signature.Stage;
        // Parameters are checked in their own scope to catch repeated names, then unbound until
        // the body is checked, so the function name binds in the enclosing scope.
        if (enterScope() == false)
        {
            return NO_SYMBOL;
        }
        getSymbol(symbol).FirstMember = static_cast<uint32>(mModel.Members.GetSize());
        const uint32 body = findBody(node);
        for (uint32 child = nextSibling(returnNode); child != body && child != NO_NODE && mIsFatal == false;
             child = nextSibling(child))
        {
            checkParameter(symbol, child, signature.Stage, body != NO_NODE);
        }
        mScopes.Leave();
        if (signature.Stage == EntryStage::Compute && returnType != TypeTable::VOID_TYPE)
        {
            report(DiagnosticCode::InvalidReturn, returnNode, ComposeMessage("compute entry points return void"));
        }
        if (signature.IsEntry == true && structSymbol != NO_SYMBOL)
        {
            report(DiagnosticCode::InvalidAttribute, node, ComposeMessage("entry points are free functions"));
        }
        getSymbol(symbol).IsDefined = body != NO_NODE;
        if (body != NO_NODE && mIsInExtern == true)
        {
            report(DiagnosticCode::InvalidInitializer,
                   body,
                   ComposeMessage("'extern slang' functions are declared without a body"));
        }
        const bool isRequirement =
            structSymbol != NO_SYMBOL && mModel.Symbols[structSymbol].Kind == SymbolKind::Interface;
        if (body == NO_NODE && mIsInExtern == false && structSymbol != NO_SYMBOL && isRequirement == false)
        {
            report(DiagnosticCode::UndefinedFunction, node, ComposeMessage("methods are defined in their struct"));
        }
        if (body != NO_NODE && isRequirement == true)
        {
            report(DiagnosticCode::InvalidInitializer,
                   body,
                   ComposeMessage("interface methods are requirements without a body; conforming types define them"));
        }
        if (signature.IsEntry == true && mTemplateParameters.IsEmpty() == false)
        {
            report(DiagnosticCode::InvalidAttribute, node, ComposeMessage("entry points cannot be templates"));
        }
        if (mIsSpecializing == true)
        {
            // A specialization is reached through its template; its name is never looked up.
            return symbol;
        }
        return registerFunction(symbol, structSymbol);
    }

    /// The body Block of function declaration `node`, or NO_NODE.
    [[nodiscard]] uint32 findBody(uint32 node) const noexcept
    {
        uint32 child = firstChild(node);
        while (child != NO_NODE && getKind(child) != SyntaxKind::Block)
        {
            child = nextSibling(child);
        }
        return child;
    }

    /// Check the body of a function whose signature registered as `symbol`.
    void checkFunctionBody(uint32 node, uint32 symbol) noexcept
    {
        if (symbol == NO_SYMBOL || mIsInExtern == true)
        {
            return;
        }
        const uint32 body = findBody(node);
        if (body == NO_NODE)
        {
            return;
        }
        const Symbol& function = mModel.Symbols[symbol];
        FunctionContext context;
        context.Function = symbol;
        context.ReturnType = function.Type;
        context.Struct = function.Parent;
        context.IsMutating = function.IsMutating;
        const FunctionContext outer = mFunction;
        mFunction = context;
        // Fields and methods sit in a scope outside the parameters, which may shadow them.
        if (enterScope() == false)
        {
            return;
        }
        if (function.Parent != NO_SYMBOL)
        {
            bindStructMembers(function.Parent);
        }
        if (enterScope() == true)
        {
            // The parameters of this declaration; a definition after a declaration has its own.
            for (uint32 child = firstChild(node); child != NO_NODE; child = nextSibling(child))
            {
                if (getKind(child) == SyntaxKind::Parameter && mModel.NodeSymbols[child] != NO_SYMBOL)
                {
                    (void)bindSymbol(mModel.NodeSymbols[child]);
                }
            }
            checkBlockStatements(body);
            mScopes.Leave();
        }
        mScopes.Leave();
        mFunction = outer;
    }

    void checkFunction(uint32 node, uint32 structSymbol) noexcept
    {
        checkFunctionBody(node, checkFunctionSignature(node, structSymbol));
    }

    /// Bind the fields and methods of `structSymbol` in the current scope, for method bodies.
    void bindStructMembers(uint32 structSymbol) noexcept
    {
        // An extension's methods see the struct's members and those of its earlier extensions.
        if (mModel.Symbols[structSymbol].Kind == SymbolKind::Extension)
        {
            const uint32 extended = mModel.Symbols[structSymbol].Parent;
            bindOwnMembers(extended);
            for (const uint32 extension : mExtensions)
            {
                if (mModel.Symbols[extension].Parent == extended && mIsFatal == false)
                {
                    bindOwnMembers(extension);
                }
            }
            return;
        }
        bindOwnMembers(structSymbol);
    }

    void bindOwnMembers(uint32 structSymbol) noexcept
    {
        const Symbol& declared = mModel.Symbols[structSymbol];
        for (uint32 i = 0; i < declared.MemberCount; ++i)
        {
            const uint32 member = mModel.Members[declared.FirstMember + i];
            if (member == NO_SYMBOL)
            {
                continue;
            }
            uint32 previous = ScopeTable::UNBOUND;
            const internal::ScopeOutcome outcome = mScopes.TryBind(getSymbolName(member), member, previous);
            if (outcome != internal::ScopeOutcome::Ok)
            {
                failScope(outcome, mModel.Symbols[member].NameToken);
                return;
            }
        }
    }

    /// Register a function under its name: a new overload, or the definition of an earlier
    /// declaration with the same parameters. Returns the symbol calls bind to, or NO_SYMBOL for a
    /// redeclaration.
    [[nodiscard]] uint32 registerFunction(uint32 symbol, uint32 structSymbol) noexcept
    {
        const std::string_view name = getSymbolName(symbol);
        uint32 head = NO_SYMBOL;
        if (structSymbol != NO_SYMBOL)
        {
            head = findMember(structSymbol, name, SymbolKind::Function);
        }
        else
        {
            const uint32 bound = mScopes.Find(name);
            head = bound == ScopeTable::UNBOUND ? NO_SYMBOL : bound;
        }
        if (head != NO_SYMBOL && mModel.Symbols[head].Kind == SymbolKind::Function &&
            mModel.Symbols[head].Parent == structSymbol)
        {
            for (uint32 candidate = head; candidate != NO_SYMBOL; candidate = mNextOverloads[candidate])
            {
                if (areSameParameters(candidate, symbol, false) == false)
                {
                    continue;
                }
                // Overload choice ignores call-site marks, so such overloads could never be called.
                if (areSameParameters(candidate, symbol, true) == false)
                {
                    reportAtToken(DiagnosticCode::Redeclaration,
                                  getSymbol(symbol).NameToken,
                                  ComposeMessage("'",
                                                 name,
                                                 "' has an overload with these parameter types; overloads cannot "
                                                 "differ only in parameter directions"));
                    return NO_SYMBOL;
                }
                Symbol& earlier = getSymbol(candidate);
                if (earlier.IsDefined == false && getSymbol(symbol).IsDefined == true &&
                    earlier.Type == getSymbol(symbol).Type)
                {
                    // A definition after its declaration: calls bind to the definition.
                    earlier.IsDefined = true;
                    earlier.Declaration = getSymbol(symbol).Declaration;
                    earlier.FirstMember = getSymbol(symbol).FirstMember;
                    mModel.NodeSymbols[getSymbol(symbol).Declaration] = candidate;
                    return candidate;
                }
                reportAtToken(DiagnosticCode::Redeclaration,
                              getSymbol(symbol).NameToken,
                              ComposeMessage("'", name, "' is already declared with these parameters"));
                return NO_SYMBOL;
            }
            uint32 last = head;
            while (mNextOverloads[last] != NO_SYMBOL)
            {
                last = mNextOverloads[last];
            }
            mNextOverloads[last] = symbol;
            return symbol;
        }
        if (structSymbol != NO_SYMBOL)
        {
            if (findMember(structSymbol, name, SymbolKind::Field) != NO_SYMBOL)
            {
                reportAtToken(DiagnosticCode::Redeclaration,
                              getSymbol(symbol).NameToken,
                              ComposeMessage("'", name, "' is already a field of this struct"));
                return NO_SYMBOL;
            }
            // checkStruct reserved this method's slot after the fields.
            mModel.Members[mNextMethodSlot] = symbol;
            ++mNextMethodSlot;
            ++getSymbol(structSymbol).MemberCount;
            return symbol;
        }
        uint32 previous = ScopeTable::UNBOUND;
        const internal::ScopeOutcome outcome = mScopes.TryBind(name, symbol, previous);
        if (outcome != internal::ScopeOutcome::Ok)
        {
            failScope(outcome, getSymbol(symbol).NameToken);
            return NO_SYMBOL;
        }
        if (previous != ScopeTable::UNBOUND)
        {
            reportAtToken(DiagnosticCode::Redeclaration,
                          getSymbol(symbol).NameToken,
                          ComposeMessage("'", name, "' is already declared in this scope"));
            return NO_SYMBOL;
        }
        return symbol;
    }

    /// Check parameter `node` of `function`; `hasBody` is true when the declaration has a LUSL body.
    void checkParameter(uint32 function, uint32 node, EntryStage stage, bool hasBody) noexcept
    {
        const SyntaxNode& syntax = getNode(node);
        const uint32 typeNode = firstChild(node);
        const bool canInferArrayLength = mIsInExtern == true && syntax.Direction == ParameterDirection::In;
        uint32 type = rejectInterfaceValue(
            applyArraySizes(resolveType(typeNode), nextSibling(typeNode), false, canInferArrayLength),
            typeNode);
        if (isResource(type) == true && (stage != EntryStage::None || syntax.Direction == ParameterDirection::Out ||
                                         syntax.Direction == ParameterDirection::Inout))
        {
            report(DiagnosticCode::TypeMismatch,
                   typeNode,
                   stage != EntryStage::None
                       ? ComposeMessage("entry points read resources as top-level bindings, not parameters")
                       : ComposeMessage("resources are passed as 'in' parameters; they cannot be written"));
            type = TypeTable::ERROR_TYPE;
        }
        if (type == TypeTable::VOID_TYPE)
        {
            report(DiagnosticCode::UnknownType, typeNode, ComposeMessage("a parameter cannot be void"));
            type = TypeTable::ERROR_TYPE;
        }
        uint32 child = nextSibling(typeNode);
        while (child != NO_NODE && getKind(child) == SyntaxKind::ArraySize)
        {
            child = nextSibling(child);
        }
        uint32 semantic = NO_NODE;
        if (child != NO_NODE && getKind(child) == SyntaxKind::Semantic)
        {
            semantic = child;
            child = nextSibling(child);
        }
        const StageValue value = checkSemantic(node, semantic, type, stage);
        const uint32 initializer = child;
        const bool isWritten =
            syntax.Direction == ParameterDirection::Out || syntax.Direction == ParameterDirection::Inout;
        const bool hasEntryValue = isWritten == true && initializer != NO_NODE &&
                                   checkOutputInitializer(function, node, initializer, type, hasBody) == true;
        if (isWritten == false && initializer != NO_NODE)
        {
            checkParameterDefault(initializer, type);
        }
        const uint32 symbol = createSymbol(SymbolKind::Parameter, syntax.Token, node);
        if (symbol == NO_SYMBOL || addMember(symbol) == false)
        {
            return;
        }
        Symbol& declared = getSymbol(symbol);
        declared.Type = type;
        declared.Direction = syntax.Direction;
        declared.Parent = function;
        declared.HasDefault = isWritten == false && initializer != NO_NODE;
        declared.HasEntryValue = hasEntryValue;
        declared.Value = value;
        declared.IsUniform = syntax.IsUniform == true && checkUniformParameter(node, stage) == true;
        declared.IsConstParameter = syntax.IsConst == true && checkConstParameter(node) == true;
        ++getSymbol(function).MemberCount;
        mModel.NodeTypes[node] = type;
        (void)bindSymbol(symbol);
    }

    /// Check the default `value` of an input parameter of `type`: the constant a call that leaves the
    /// parameter out passes.
    void checkParameterDefault(uint32 value, uint32 type) noexcept
    {
        if (getKind(value) == SyntaxKind::VoidInitializer)
        {
            report(DiagnosticCode::InvalidInitializer,
                   value,
                   ComposeMessage("a parameter default cannot be '= void'; write a constant, or remove it so every "
                                  "call supplies the argument"),
                   makeInitializerRemovalFix(value));
            return;
        }
        if (getType(type).Kind == TypeKind::Array && getType(type).Count == 0)
        {
            report(DiagnosticCode::InvalidInitializer,
                   value,
                   ComposeMessage("an array parameter with an inferred length cannot have a default"));
        }
        (void)checkExpression(value, type);
        (void)coerce(value, type, false);
        if (isConstantExpression(value) == false)
        {
            report(DiagnosticCode::NotConstant,
                   value,
                   ComposeMessage("a parameter default must be a constant expression"));
        }
    }

    /// @brief Check the initializer `value` of `out` or `inout` parameter `node` of `function`, and
    /// return whether it is the parameter's entry value.
    ///
    /// Only an `out` parameter of a function with a LUSL body takes one: a constant expression, or the
    /// literal 0 of any type with a zero, that the function assigns before its first statement
    /// (docs/architecture/shading-language.md#output-parameter-initializers). The call supplies the
    /// destination either way, so this never makes an argument optional.
    [[nodiscard]] bool
    checkOutputInitializer(uint32 function, uint32 node, uint32 value, uint32 type, bool hasBody) noexcept
    {
        const std::string_view name = spellNode(node);
        if (getNode(node).Direction == ParameterDirection::Inout)
        {
            report(DiagnosticCode::DirectionMismatch,
                   value,
                   ComposeMessage("inout parameter '",
                                  name,
                                  "' starts with the caller's value; remove the initializer, or declare the parameter "
                                  "'out' to start from a constant"),
                   makeInitializerRemovalFix(value));
            return false;
        }
        if (hasBody == false)
        {
            report(DiagnosticCode::InvalidInitializer,
                   value,
                   mIsInExtern == true
                       ? ComposeMessage("'extern slang' declares no body that could initialize '",
                                        name,
                                        "'; remove the initializer and assign the output in the Slang file")
                       : ComposeMessage("this declaration has no body that could initialize '",
                                        name,
                                        "'; remove the initializer and write it on the definition"),
                   makeInitializerRemovalFix(value));
            return false;
        }
        if (getKind(value) == SyntaxKind::VoidInitializer)
        {
            report(DiagnosticCode::InvalidInitializer,
                   value,
                   ComposeMessage("out parameter '",
                                  name,
                                  "' cannot be '= void'; write a constant, or remove it and assign '",
                                  name,
                                  "' in the body"),
                   makeInitializerRemovalFix(value));
            return false;
        }
        if (isError(checkExpression(value, type)) == true || isError(type) == true)
        {
            return false;
        }
        if (isConstantExpression(value) == false || readsInvocation(value) == true)
        {
            report(DiagnosticCode::NotConstant,
                   value,
                   ComposeMessage("the initializer of out parameter '",
                                  name,
                                  "' must be a constant expression; assign a run-time value at the start of the body"));
            return false;
        }
        // Each instance of a specialized template checks the constant against its concrete type.
        if (getType(type).Kind == TypeKind::TypeParameter && isSpecializedName(getSymbolName(function)) == true)
        {
            return true;
        }
        const TypeKind kind = getType(type).Kind;
        if (mModel.NodeTypes[value] != type && isZeroLiteral(value) == false && isOpaque(type) == false &&
            (kind == TypeKind::Struct || kind == TypeKind::Array))
        {
            // No conversion builds these, so the mismatch message's `Type(value)` would not compile.
            const TypeNameText typeName = nameOf(type);
            report(DiagnosticCode::TypeMismatch,
                   value,
                   ComposeMessage("out parameter '",
                                  name,
                                  "' is ",
                                  typeName.GetView(),
                                  kind == TypeKind::Struct ? "; write 0 or '{ .Field = value }'"
                                                           : "; write 0 and assign elements in the body"));
            return false;
        }
        return coerce(value, type, true);
    }

    /// The fix that removes ` = value` from a parameter.
    [[nodiscard]] DiagnosticFix makeInitializerRemovalFix(uint32 value) const noexcept
    {
        internal::FixBuilder fix(mRequest, mInput);
        fix.RemoveRangeAndLeadingSpace(getNode(value).FirstToken - 1, getNode(value).LastToken);
        return fix.GetFix();
    }

    /// True when `node` has a value only while a shader runs although its arguments are constant: a
    /// texture or buffer operation, or a derivative.
    [[nodiscard]] bool readsInvocation(uint32 node) const noexcept
    {
        if (getKind(node) == SyntaxKind::CallExpression)
        {
            const std::string_view callee = spellNode(firstChild(node));
            const bool isDerivative = mModel.NodeCallKinds[node] == CallKind::Intrinsic &&
                                      (callee == "ddx" || callee == "ddy" || callee == "fwidth");
            if (mModel.NodeCallKinds[node] == CallKind::ResourceMethod || isDerivative == true)
            {
                return true;
            }
        }
        for (uint32 child = firstChild(node); child != NO_NODE; child = nextSibling(child))
        {
            if (readsInvocation(child) == true)
            {
                return true;
            }
        }
        return false;
    }

    /// @brief True when `const` may qualify parameter `node`: an `in` parameter.
    ///
    /// An `out` or `inout` parameter exists to be written, so `const` contradicts it. The fix
    /// removes `const`, which keeps the parameter's meaning for its callers; the message also names
    /// the other repair, dropping the direction to make a read-only input.
    [[nodiscard]] bool checkConstParameter(uint32 node) noexcept
    {
        const SyntaxNode& syntax = getNode(node);
        if (syntax.Direction != ParameterDirection::Out && syntax.Direction != ParameterDirection::Inout)
        {
            return true;
        }
        const std::string_view direction = syntax.Direction == ParameterDirection::Out ? "out" : "inout";
        internal::FixBuilder fix(mRequest, mInput);
        fix.Remove(syntax.FirstToken);
        report(DiagnosticCode::DirectionMismatch,
               node,
               ComposeMessage("parameter '",
                              spell(syntax.Token),
                              "' is both 'const' and '",
                              direction,
                              "'; remove 'const' to keep writing it, or remove '",
                              direction,
                              "' to make it a read-only input"),
               fix.GetFix());
        return false;
    }

    /// True when `uniform` may qualify parameter `node`: an `in` parameter of an ordinary function.
    [[nodiscard]] bool checkUniformParameter(uint32 node, EntryStage stage) noexcept
    {
        const SyntaxNode& syntax = getNode(node);
        if (syntax.Direction == ParameterDirection::Out || syntax.Direction == ParameterDirection::Inout)
        {
            report(DiagnosticCode::InvalidUniformParameter,
                   node,
                   ComposeMessage("'uniform' applies to 'in' parameters only; remove it, or pass the value 'in "
                                  "uniform' and return the result"));
            return false;
        }
        if (stage != EntryStage::None)
        {
            report(DiagnosticCode::InvalidUniformParameter,
                   node,
                   ComposeMessage("an entry point's inputs have fixed uniformity; remove 'uniform', and read "
                                  "values every invocation shares from a ConstantBuffer"));
            return false;
        }
        return true;
    }

    /// @brief Check a parameter's semantic for an entry point of `stage`.
    ///
    /// Compute parameters need a system value. Vertex and fragment parameters take one only for
    /// system values (`VertexIndex`, `InstanceIndex`, `FrontFacing`); their other inputs are
    /// attributes or the stage interface, laid out by layoutStageInterfaces. Returns what a
    /// vertex or fragment system-value parameter carries.
    [[nodiscard]] StageValue checkSemantic(uint32 parameter, uint32 semantic, uint32 type, EntryStage stage) noexcept
    {
        const bool isWritten = getNode(parameter).Direction == ParameterDirection::Out ||
                               getNode(parameter).Direction == ParameterDirection::Inout;
        if (semantic == NO_NODE)
        {
            if (stage == EntryStage::Compute)
            {
                report(DiagnosticCode::InvalidSemantic,
                       parameter,
                       ComposeMessage("compute entry point parameters need a system-value semantic"));
            }
            else if (stage != EntryStage::None && isWritten == true)
            {
                report(DiagnosticCode::InvalidSemantic,
                       parameter,
                       ComposeMessage("entry point parameters are inputs; return the outputs"));
            }
            return StageValue::None;
        }
        if (stage == EntryStage::None)
        {
            report(DiagnosticCode::InvalidSemantic,
                   semantic,
                   ComposeMessage("semantics apply to entry point parameters only"));
            return StageValue::None;
        }
        const std::string_view name = spellNode(semantic);
        uint32 expected = NO_TYPE;
        StageValue value = StageValue::None;
        constexpr uint32 THREAD_ID_COMPONENTS = 3;
        std::string_view choices;
        switch (stage)
        {
            case EntryStage::Compute:
                if (name == "DispatchThreadId" || name == "GroupThreadId" || name == "GroupId")
                {
                    expected = mTypes.GetVector(ScalarKind::Uint32, THREAD_ID_COMPONENTS);
                }
                else if (name == "GroupIndex")
                {
                    expected = mTypes.GetScalar(ScalarKind::Uint32);
                }
                choices = "a compute semantic; use DispatchThreadId, GroupThreadId, GroupId or GroupIndex";
                break;
            case EntryStage::Vertex:
                if (name == "VertexIndex" || name == "InstanceIndex")
                {
                    expected = mTypes.GetScalar(ScalarKind::Uint32);
                    value = name == "VertexIndex" ? StageValue::VertexIndex : StageValue::InstanceIndex;
                }
                choices = "a vertex semantic; use VertexIndex or InstanceIndex, and leave attributes without one";
                break;
            case EntryStage::Fragment:
                if (name == "FrontFacing")
                {
                    expected = mTypes.GetScalar(ScalarKind::Bool);
                    value = StageValue::FrontFacing;
                }
                choices = "a fragment semantic; use FrontFacing, and read the stage interface without one";
                break;
            case EntryStage::None:
                break;
        }
        if (expected == NO_TYPE)
        {
            report(DiagnosticCode::InvalidSemantic, semantic, ComposeMessage("'", name, "' is not ", choices));
            return StageValue::None;
        }
        if (isError(type) == false && type != expected)
        {
            const TypeNameText expectedName = nameOf(expected);
            report(DiagnosticCode::InvalidSemantic,
                   semantic,
                   ComposeMessage("'", name, "' has type ", expectedName.GetView()));
        }
        if (isWritten == true)
        {
            report(DiagnosticCode::InvalidSemantic, semantic, ComposeMessage("system values are inputs"));
        }
        return value;
    }

    // ----- Stage interfaces ----------------------------------------------------------------------

    /// What a struct is in the stage interfaces of a module.
    enum class StructRole : foundation::uint8
    {
        VertexInput,
        StageInterface,
        FragmentOutput,
    };

    struct StructRoleRecord final
    {
        uint32 Struct = NO_SYMBOL;
        StructRole Role = StructRole::VertexInput;
    };

    /// True for the values a stage interface carries: 32-bit float or integer scalars and vectors.
    [[nodiscard]] bool isStageValueType(uint32 type) const noexcept
    {
        const SemanticType& shape = getType(type);
        return (shape.Kind == TypeKind::Scalar || shape.Kind == TypeKind::Vector) &&
               (shape.Scalar == ScalarKind::Float32 || shape.Scalar == ScalarKind::Int32 ||
                shape.Scalar == ScalarKind::Uint32);
    }

    [[nodiscard]] static std::string_view describeRole(StructRole role) noexcept
    {
        switch (role)
        {
            case StructRole::VertexInput:
                return "vertex input";
            case StructRole::StageInterface:
                return "stage interface";
            case StructRole::FragmentOutput:
                return "fragment output";
        }
        return {};
    }

    /// Record that `structSymbol` plays `role`; false (reported) when it already plays another.
    [[nodiscard]] bool claimRole(uint32 structSymbol, StructRole role, uint32 node, bool& outIsNew) noexcept
    {
        outIsNew = true;
        for (const StructRoleRecord& record : mStructRoles)
        {
            if (record.Struct != structSymbol)
            {
                continue;
            }
            outIsNew = false;
            if (record.Role != role)
            {
                report(DiagnosticCode::InvalidStageInterface,
                       node,
                       ComposeMessage("'",
                                      getSymbolName(structSymbol),
                                      "' is already a ",
                                      describeRole(record.Role),
                                      " struct; a struct has one role, so declare another struct for the ",
                                      describeRole(role)));
                return false;
            }
            return true;
        }
        StructRoleRecord record;
        record.Struct = structSymbol;
        record.Role = role;
        if (mStructRoles.TryAdd(record) == false)
        {
            mSink.ReportOutOfMemory();
            mIsFatal = true;
            return false;
        }
        return true;
    }

    /// Locations laid out against one portable limit (limits.hpp). Fields past the limit are
    /// counted but take no location, so one diagnostic can name the total.
    struct LocationBudget final
    {
        /// The next location, which is also the number of fields counted so far.
        uint32 Next = 0;
        /// MAX_VERTEX_ATTRIBUTES, MAX_INTER_STAGE_VARIABLES or MAX_COLOR_TARGETS.
        uint32 Limit = 0;
        /// The declaration of the first field past Limit, or NO_NODE.
        uint32 FirstExcess = NO_NODE;
    };

    [[nodiscard]] static LocationBudget makeBudget(foundation::usize limit) noexcept
    {
        LocationBudget budget;
        budget.Limit = static_cast<uint32>(limit);
        return budget;
    }

    /// What a LocationBudget counts, for reportExcess: "'Main' <Verb> 17 <Noun>, but portable
    /// targets admit 16 (<Constant>); ... <Repair>".
    struct LocationKind final
    {
        std::string_view Verb;
        std::string_view Noun;
        std::string_view Constant;
        std::string_view Repair;
    };

    static constexpr LocationKind VERTEX_ATTRIBUTES =
    {
        .Verb = "reads",
        .Noun = "vertex attributes",
        .Constant = "MAX_VERTEX_ATTRIBUTES",
        .Repair = "pack scalars into vectors, or read the rest from a buffer",
    };
    static constexpr LocationKind STAGE_VARYINGS =
    {
        .Verb = "passes",
        .Noun = "stage-interface varyings",
        .Constant = "MAX_INTER_STAGE_VARIABLES",
        .Repair = "pack scalars into vectors of their type, or compute values in the fragment stage",
    };
    static constexpr LocationKind COLOR_TARGETS =
    {
        .Verb = "writes",
        .Noun = "color targets",
        .Constant = "MAX_COLOR_TARGETS",
        .Repair = "write the rest in another pass",
    };

    /// Report a layout that counted more than `budget.Limit` locations, at the first field past it.
    void reportExcess(const LocationBudget& budget, uint32 function, const LocationKind& kind) noexcept
    {
        if (budget.FirstExcess == NO_NODE)
        {
            return;
        }
        report(DiagnosticCode::InvalidStageInterface,
               budget.FirstExcess,
               ComposeMessage("'",
                              getSymbolName(function),
                              "' ",
                              kind.Verb,
                              " ",
                              uint64{budget.Next},
                              " ",
                              kind.Noun,
                              ", but portable targets admit ",
                              uint64{budget.Limit},
                              " (",
                              kind.Constant,
                              "); this is the first past the limit; ",
                              kind.Repair));
    }

    /// Give `symbol` the next location of `inoutBudget`; past its limit, count the field and
    /// remember the first one for reportExcess.
    [[nodiscard]] bool
    assignLocation(uint32 symbol, StageValue value, LocationBudget& inoutBudget, uint32 node) noexcept
    {
        if (inoutBudget.Next >= inoutBudget.Limit)
        {
            if (inoutBudget.FirstExcess == NO_NODE)
            {
                inoutBudget.FirstExcess = node;
            }
            ++inoutBudget.Next;
            return false;
        }
        Symbol& declared = getSymbol(symbol);
        if (declared.Location != NO_LOCATION && declared.Location != inoutBudget.Next)
        {
            report(DiagnosticCode::InvalidStageInterface,
                   node,
                   ComposeMessage("'",
                                  getSymbolName(declared.Parent),
                                  "' would take different locations in two entry points; declare it as their "
                                  "first input, or use one struct per entry point"));
            return false;
        }
        declared.Value = value;
        declared.Location = inoutBudget.Next;
        ++inoutBudget.Next;
        return true;
    }

    /// Lay out the vertex inputs of vertex entry point `function`: attributes take locations from 0
    /// in declaration order, struct fields flattened, at most MAX_VERTEX_ATTRIBUTES of them.
    void layoutVertexInputs(uint32 function) noexcept
    {
        const Symbol& declared = mModel.Symbols[function];
        LocationBudget budget = makeBudget(MAX_VERTEX_ATTRIBUTES);
        for (uint32 i = 0; i < declared.MemberCount && mIsFatal == false; ++i)
        {
            const uint32 parameter = mModel.Members[declared.FirstMember + i];
            const Symbol& input = mModel.Symbols[parameter];
            if (input.Value != StageValue::None || isError(input.Type) == true)
            {
                continue;
            }
            const SemanticType& shape = getType(input.Type);
            if (isStageValueType(input.Type) == true)
            {
                (void)assignLocation(parameter, StageValue::Attribute, budget, input.Declaration);
                continue;
            }
            bool isNew = false;
            if (shape.Kind != TypeKind::Struct || isOpaque(input.Type) == true ||
                mModel.Symbols[shape.Symbol].IsExtern == true)
            {
                const TypeNameText found = nameOf(input.Type);
                report(DiagnosticCode::InvalidStageInterface,
                       input.Declaration,
                       ComposeMessage("a vertex attribute is a 32-bit numeric scalar or vector, or a LUSL struct of "
                                      "them, not ",
                                      found.GetView()));
                continue;
            }
            if (claimRole(shape.Symbol, StructRole::VertexInput, input.Declaration, isNew) == false)
            {
                continue;
            }
            const Symbol& structure = mModel.Symbols[shape.Symbol];
            for (uint32 k = 0; k < structure.MemberCount; ++k)
            {
                const uint32 field = mModel.Members[structure.FirstMember + k];
                const Symbol& member = mModel.Symbols[field];
                if (member.Kind != SymbolKind::Field)
                {
                    continue;
                }
                if (isStageValueType(member.Type) == false || member.Value == StageValue::ClipPosition ||
                    member.Value == StageValue::Depth)
                {
                    report(DiagnosticCode::InvalidStageInterface,
                           member.Declaration,
                           ComposeMessage("vertex input fields are 32-bit numeric scalars or vectors without "
                                          "semantics"));
                    continue;
                }
                (void)assignLocation(field, StageValue::Attribute, budget, member.Declaration);
            }
        }
        reportExcess(budget, function, VERTEX_ATTRIBUTES);
    }

    /// Lay out stage-interface struct `type` of entry point `function`: one `: ClipPosition` field,
    /// and at most MAX_INTER_STAGE_VARIABLES varyings from 0 in field order. Returns false when
    /// `type` is not a valid stage interface.
    [[nodiscard]] bool layoutInterface(uint32 type, uint32 function, uint32 node) noexcept
    {
        const SemanticType& shape = getType(type);
        if (shape.Kind != TypeKind::Struct || isOpaque(type) == true || mModel.Symbols[shape.Symbol].IsExtern == true)
        {
            const TypeNameText found = nameOf(type);
            report(DiagnosticCode::InvalidStageInterface,
                   node,
                   ComposeMessage("the stage interface is a LUSL struct with a 'float32x4 name : ClipPosition' "
                                  "field, not ",
                                  found.GetView()));
            return false;
        }
        bool isNew = false;
        if (claimRole(shape.Symbol, StructRole::StageInterface, node, isNew) == false)
        {
            return false;
        }
        if (isNew == false)
        {
            return true;
        }
        const Symbol& structure = mModel.Symbols[shape.Symbol];
        LocationBudget budget = makeBudget(MAX_INTER_STAGE_VARIABLES);
        uint32 positionCount = 0;
        for (uint32 k = 0; k < structure.MemberCount; ++k)
        {
            const uint32 field = mModel.Members[structure.FirstMember + k];
            const Symbol& member = mModel.Symbols[field];
            if (member.Kind != SymbolKind::Field)
            {
                continue;
            }
            if (member.Value == StageValue::ClipPosition)
            {
                ++positionCount;
                continue;
            }
            if (member.Value == StageValue::Depth || isStageValueType(member.Type) == false)
            {
                report(DiagnosticCode::InvalidStageInterface,
                       member.Declaration,
                       ComposeMessage("stage-interface fields are 32-bit numeric scalars or vectors; ': Depth' "
                                      "belongs to a fragment output"));
                continue;
            }
            (void)assignLocation(field, StageValue::Varying, budget, member.Declaration);
        }
        reportExcess(budget, function, STAGE_VARYINGS);
        if (positionCount != 1)
        {
            report(DiagnosticCode::InvalidStageInterface,
                   structure.Declaration,
                   ComposeMessage("a stage interface has exactly one 'float32x4 name : ClipPosition' field, not ",
                                  uint64{positionCount}));
            return false;
        }
        return true;
    }

    /// Lay out the output of fragment entry point `function`: a scalar or vector is target 0; a
    /// struct writes at most MAX_COLOR_TARGETS targets from 0 in field order and at most one
    /// `: Depth` field.
    void layoutFragmentOutput(uint32 function) noexcept
    {
        const Symbol& declared = mModel.Symbols[function];
        const uint32 type = declared.Type;
        if (type == TypeTable::VOID_TYPE || isError(type) == true || isStageValueType(type) == true)
        {
            return;
        }
        const SemanticType& shape = getType(type);
        const uint32 returnNode = skipAttributes(firstChild(declared.Declaration));
        bool isNew = false;
        if (shape.Kind != TypeKind::Struct || isOpaque(type) == true || mModel.Symbols[shape.Symbol].IsExtern == true)
        {
            const TypeNameText found = nameOf(type);
            report(DiagnosticCode::InvalidStageInterface,
                   returnNode,
                   ComposeMessage("a fragment entry point returns void, a 32-bit numeric scalar or vector, or a "
                                  "LUSL struct of targets, not ",
                                  found.GetView()));
            return;
        }
        if (claimRole(shape.Symbol, StructRole::FragmentOutput, returnNode, isNew) == false || isNew == false)
        {
            return;
        }
        const Symbol& structure = mModel.Symbols[shape.Symbol];
        LocationBudget budget = makeBudget(MAX_COLOR_TARGETS);
        uint32 depthCount = 0;
        for (uint32 k = 0; k < structure.MemberCount; ++k)
        {
            const uint32 field = mModel.Members[structure.FirstMember + k];
            const Symbol& member = mModel.Symbols[field];
            if (member.Kind != SymbolKind::Field)
            {
                continue;
            }
            if (member.Value == StageValue::Depth)
            {
                ++depthCount;
                continue;
            }
            if (member.Value == StageValue::ClipPosition || isStageValueType(member.Type) == false)
            {
                report(DiagnosticCode::InvalidStageInterface,
                       member.Declaration,
                       ComposeMessage("fragment output fields are 32-bit numeric scalars or vectors, plus at most "
                                      "one 'float32 name : Depth'"));
                continue;
            }
            (void)assignLocation(field, StageValue::Target, budget, member.Declaration);
        }
        reportExcess(budget, function, COLOR_TARGETS);
        if (depthCount > 1)
        {
            report(DiagnosticCode::InvalidStageInterface,
                   structure.Declaration,
                   ComposeMessage("a fragment output has at most one ': Depth' field"));
        }
    }

    /// Number of varyings stage-interface struct `type` declares, whether or not they fit
    /// MAX_INTER_STAGE_VARIABLES; zero when `type` is not a LUSL struct.
    [[nodiscard]] uint32 countVaryings(uint32 type) const noexcept
    {
        if (type == NO_TYPE || isError(type) == true || getType(type).Kind != TypeKind::Struct ||
            isOpaque(type) == true)
        {
            return 0;
        }
        const Symbol& structure = mModel.Symbols[getType(type).Symbol];
        uint32 count = 0;
        for (uint32 k = 0; k < structure.MemberCount; ++k)
        {
            const Symbol& member = mModel.Symbols[mModel.Members[structure.FirstMember + k]];
            if (member.Kind == SymbolKind::Field && member.Value != StageValue::ClipPosition &&
                member.Value != StageValue::Depth && isStageValueType(member.Type) == true)
            {
                ++count;
            }
        }
        return count;
    }

    /// WebGPU counts fragment system-value inputs such as `front_facing` against
    /// `maxInterStageShaderVariables`, so `: FrontFacing` takes one of the
    /// MAX_INTER_STAGE_VARIABLES that fragment entry point `function` reads with `interfaceType`.
    /// `systemValue` is the counted parameter, or NO_NODE. A stage interface already over the limit
    /// has been reported by layoutInterface.
    ///
    /// Thanks to the W3C GPU for the Web Working Group, WebGPU, "Validating inter-stage interfaces"
    /// and "Inter-Stage Builtins": https://www.w3.org/TR/webgpu/#abstract-opdef-validating-inter-stage-interfaces
    void checkCountedSystemValues(uint32 function, uint32 interfaceType, uint32 systemValue) noexcept
    {
        if (systemValue == NO_NODE)
        {
            return;
        }
        const uint32 varyings = countVaryings(interfaceType);
        const uint32 total = varyings + 1;
        if (varyings > MAX_INTER_STAGE_VARIABLES || total <= MAX_INTER_STAGE_VARIABLES)
        {
            return;
        }
        report(DiagnosticCode::InvalidStageInterface,
               systemValue,
               ComposeMessage("'",
                              getSymbolName(function),
                              "' reads ",
                              uint64{varyings},
                              " varyings and ': FrontFacing', which WebGPU counts as one more: ",
                              uint64{total},
                              ", but portable targets admit ",
                              uint64{MAX_INTER_STAGE_VARIABLES},
                              " (MAX_INTER_STAGE_VARIABLES); remove a varying or pack scalars into vectors"));
    }

    /// Lay out every vertex and fragment entry point's interface, and require one stage-interface
    /// struct per module, so the locations the vertex stage writes are the ones the fragment stage
    /// reads.
    void layoutStageInterfaces() noexcept
    {
        uint32 moduleInterface = NO_TYPE;
        const auto useInterface = [this, &moduleInterface](uint32 type,
                                                           uint32 function,
                                                           uint32 node) { // ludus-style: inferred-type: lambda closure
            if (layoutInterface(type, function, node) == false)
            {
                return;
            }
            if (moduleInterface == NO_TYPE)
            {
                moduleInterface = type;
                return;
            }
            if (type != moduleInterface)
            {
                const TypeNameText first = nameOf(moduleInterface);
                const TypeNameText found = nameOf(type);
                report(DiagnosticCode::InvalidStageInterface,
                       node,
                       ComposeMessage("the module's stage interface is ",
                                      first.GetView(),
                                      ", so this entry point cannot use ",
                                      found.GetView(),
                                      "; one struct carries the vertex outputs to the fragment inputs"));
            }
        };
        for (uint32 symbol = mIntrinsicCount; symbol < mModel.Symbols.GetSize() && mIsFatal == false; ++symbol)
        {
            const Symbol& declared = mModel.Symbols[symbol];
            if (declared.Kind != SymbolKind::Function || declared.Declaration == NO_NODE ||
                (declared.Stage != EntryStage::Vertex && declared.Stage != EntryStage::Fragment))
            {
                continue;
            }
            const uint32 returnNode = skipAttributes(firstChild(declared.Declaration));
            if (declared.Stage == EntryStage::Vertex)
            {
                layoutVertexInputs(symbol);
                if (isError(declared.Type) == false)
                {
                    useInterface(declared.Type, symbol, returnNode);
                }
                continue;
            }
            uint32 interfaceCount = 0;
            uint32 interfaceType = NO_TYPE;
            uint32 countedSystemValue = NO_NODE;
            for (uint32 i = 0; i < declared.MemberCount; ++i)
            {
                const Symbol& input = mModel.Symbols[mModel.Members[declared.FirstMember + i]];
                if (input.Value == StageValue::FrontFacing)
                {
                    countedSystemValue = input.Declaration;
                }
                if (input.Value != StageValue::None || isError(input.Type) == true)
                {
                    continue;
                }
                ++interfaceCount;
                if (interfaceCount > 1)
                {
                    report(DiagnosticCode::InvalidStageInterface,
                           input.Declaration,
                           ComposeMessage("a fragment entry point reads one stage-interface struct, plus system "
                                          "values such as ': FrontFacing'"));
                    continue;
                }
                interfaceType = input.Type;
                useInterface(input.Type, symbol, input.Declaration);
            }
            checkCountedSystemValues(symbol, interfaceType, countedSystemValue);
            layoutFragmentOutput(symbol);
        }
    }

    void reportUndefinedFunctions() noexcept
    {
        for (uint32 symbol = mIntrinsicCount; symbol < mModel.Symbols.GetSize(); ++symbol)
        {
            const Symbol& declared = mModel.Symbols[symbol];
            if (declared.Kind == SymbolKind::Function && declared.IsDefined == false && declared.IsExtern == false &&
                declared.Parent == NO_SYMBOL && mModel.NodeSymbols[declared.Declaration] == symbol)
            {
                reportAtToken(DiagnosticCode::UndefinedFunction,
                              declared.NameToken,
                              ComposeMessage("'", getSymbolName(symbol), "' is declared but never defined"));
            }
        }
    }

    // ----- Statements ----------------------------------------------------------------------------

    void checkBlockStatements(uint32 block) noexcept
    {
        for (uint32 statement = firstChild(block); statement != NO_NODE && mIsFatal == false;
             statement = nextSibling(statement))
        {
            checkStatement(statement);
        }
    }

    void checkScopedStatement(uint32 statement) noexcept
    {
        if (enterScope() == false)
        {
            return;
        }
        checkStatement(statement);
        mScopes.Leave();
    }

    void checkStatementAttributes(uint32 node) noexcept
    {
        for (uint32 attribute = firstChild(node); attribute != NO_NODE && getKind(attribute) == SyntaxKind::Attribute;
             attribute = nextSibling(attribute))
        {
            const std::string_view name = spellNode(attribute);
            const bool isLoop = getKind(node) == SyntaxKind::ForStatement ||
                                getKind(node) == SyntaxKind::WhileStatement || getKind(node) == SyntaxKind::DoStatement;
            const bool isBranch =
                getKind(node) == SyntaxKind::IfStatement || getKind(node) == SyntaxKind::SwitchStatement;
            const bool isKnown = (isLoop == true && (name == "unroll" || name == "loop")) ||
                                 (isBranch == true && (name == "branch" || name == "flatten"));
            if (isKnown == false)
            {
                report(DiagnosticCode::InvalidAttribute,
                       attribute,
                       ComposeMessage("'",
                                      name,
                                      "' does not apply here; loops take unroll or loop, branches take "
                                      "branch or flatten"));
                continue;
            }
            for (uint32 argument = firstChild(attribute); argument != NO_NODE; argument = nextSibling(argument))
            {
                (void)checkExpression(argument, NO_TYPE);
                const IntegerConstant value = mModel.NodeIntegerConstants[argument];
                if (name != "unroll" || nextSibling(argument) != NO_NODE || value.IsKnown == false || value.Value <= 0)
                {
                    report(DiagnosticCode::InvalidAttribute,
                           attribute,
                           ComposeMessage("only '[unroll(count)]' takes an argument, a positive integer constant"));
                    break;
                }
            }
        }
    }

    void requireCondition(uint32 condition) noexcept
    {
        if (condition == NO_NODE || getKind(condition) == SyntaxKind::Empty)
        {
            return;
        }
        const uint32 type = checkExpression(condition, NO_TYPE);
        if (isError(type) == false && isBoolScalar(type) == false)
        {
            const TypeNameText found = nameOf(type);
            report(DiagnosticCode::NonBoolCondition,
                   condition,
                   ComposeMessage("conditions are bool, not ",
                                  found.GetView(),
                                  "; compare explicitly, for example 'value != 0'"),
                   makeNotZeroFix(condition, type));
        }
    }

    /// The fix that appends ` != 0` to a numeric scalar condition whose operators bind tighter than `!=`.
    [[nodiscard]] DiagnosticFix makeNotZeroFix(uint32 condition, uint32 type) const noexcept
    {
        const SemanticType& shape = getType(type);
        if (shape.Kind != TypeKind::Scalar && isUntyped(type) == false)
        {
            return DiagnosticFix{};
        }
        const SyntaxKind kind = getKind(condition);
        bool isTight = kind == SyntaxKind::Name || kind == SyntaxKind::MemberExpression ||
                       kind == SyntaxKind::CallExpression || kind == SyntaxKind::IndexExpression ||
                       kind == SyntaxKind::ParenthesizedExpression || kind == SyntaxKind::UnaryExpression ||
                       kind == SyntaxKind::NumberLiteral;
        if (kind == SyntaxKind::BinaryExpression)
        {
            const std::string_view operation = spellNode(condition);
            isTight = operation == "+" || operation == "-" || operation == "*" || operation == "/" ||
                      operation == "%" || operation == "<<" || operation == ">>";
        }
        if (isTight == false)
        {
            return DiagnosticFix{};
        }
        internal::FixBuilder fix(mRequest, mInput);
        fix.InsertAfter(getNode(condition).LastToken, " != 0");
        return fix.GetFix();
    }

    void checkStatement(uint32 node) noexcept
    {
        switch (getKind(node))
        {
            case SyntaxKind::Block:
                if (enterScope() == true)
                {
                    checkBlockStatements(node);
                    mScopes.Leave();
                }
                return;
            case SyntaxKind::VariableDeclaration:
                checkVariable(node, false);
                return;
            case SyntaxKind::ExpressionStatement:
                (void)checkExpression(firstChild(node), NO_TYPE);
                return;
            case SyntaxKind::AssignmentStatement:
                checkAssignment(node);
                return;
            case SyntaxKind::IncrementStatement:
                checkIncrement(node);
                return;
            case SyntaxKind::IfStatement: {
                checkStatementAttributes(node);
                const uint32 condition = skipAttributes(firstChild(node));
                if (getNode(node).IsConstexpr == true)
                {
                    checkConstexprIf(node, condition);
                    return;
                }
                requireCondition(condition);
                const uint32 whenTrue = condition == NO_NODE ? NO_NODE : nextSibling(condition);
                if (whenTrue != NO_NODE)
                {
                    checkScopedStatement(whenTrue);
                    if (nextSibling(whenTrue) != NO_NODE)
                    {
                        checkScopedStatement(nextSibling(whenTrue));
                    }
                }
                return;
            }
            case SyntaxKind::ForStatement:
                checkFor(node);
                return;
            case SyntaxKind::WhileStatement:
            case SyntaxKind::DoStatement: {
                checkStatementAttributes(node);
                uint32 first = skipAttributes(firstChild(node));
                const uint32 second = first == NO_NODE ? NO_NODE : nextSibling(first);
                const bool isWhile = getKind(node) == SyntaxKind::WhileStatement;
                const uint32 condition = isWhile == true ? first : second;
                const uint32 body = isWhile == true ? second : first;
                requireCondition(condition);
                ++mFunction.LoopDepth;
                if (body != NO_NODE)
                {
                    checkScopedStatement(body);
                }
                --mFunction.LoopDepth;
                return;
            }
            case SyntaxKind::SwitchStatement:
                checkSwitch(node);
                return;
            case SyntaxKind::BreakStatement:
                if (mFunction.LoopDepth == 0 && mFunction.SwitchDepth == 0)
                {
                    report(DiagnosticCode::InvalidReturn,
                           node,
                           ComposeMessage("'break' is only valid in a loop or switch"));
                }
                return;
            case SyntaxKind::ContinueStatement:
                if (mFunction.LoopDepth == 0)
                {
                    report(DiagnosticCode::InvalidReturn, node, ComposeMessage("'continue' is only valid in a loop"));
                }
                return;
            case SyntaxKind::ReturnStatement:
                checkReturn(node);
                return;
            case SyntaxKind::StaticAssert:
                checkStaticAssert(node);
                return;
            case SyntaxKind::FallthroughStatement:
                if (mFunction.SwitchDepth == 0)
                {
                    report(DiagnosticCode::InvalidSwitch, node, ComposeMessage("'[[fallthrough]]' ends a case clause"));
                }
                return;
            default:
                return;
        }
    }

    /// `if constexpr`: the condition is a constant bool, and only the branch it selects is checked;
    /// the other keeps its syntax checks only.
    void checkConstexprIf(uint32 node, uint32 condition) noexcept
    {
        const uint32 type = checkExpression(condition, NO_TYPE);
        const IntegerConstant value = getConstant(condition);
        if (isError(type) == true)
        {
            return;
        }
        if (isBoolScalar(type) == false || value.IsKnown == false)
        {
            report(DiagnosticCode::InvalidConstraint,
                   condition,
                   ComposeMessage("an 'if constexpr' condition is a constant bool, such as Concept<T> == true"));
            return;
        }
        setConstant(node, value.Value);
        const uint32 whenTrue = nextSibling(condition);
        const uint32 whenFalse = whenTrue == NO_NODE ? NO_NODE : nextSibling(whenTrue);
        const uint32 taken = value.Value != 0 ? whenTrue : whenFalse;
        if (taken != NO_NODE)
        {
            checkScopedStatement(taken);
        }
    }

    void checkFor(uint32 node) noexcept
    {
        checkStatementAttributes(node);
        if (enterScope() == false)
        {
            return;
        }
        const uint32 initializer = skipAttributes(firstChild(node));
        const uint32 condition = initializer == NO_NODE ? NO_NODE : nextSibling(initializer);
        const uint32 increment = condition == NO_NODE ? NO_NODE : nextSibling(condition);
        const uint32 body = increment == NO_NODE ? NO_NODE : nextSibling(increment);
        if (initializer != NO_NODE && getKind(initializer) != SyntaxKind::Empty)
        {
            checkStatement(initializer);
        }
        requireCondition(condition);
        if (increment != NO_NODE && getKind(increment) != SyntaxKind::Empty)
        {
            checkStatement(increment);
        }
        ++mFunction.LoopDepth;
        if (body != NO_NODE)
        {
            checkScopedStatement(body);
        }
        --mFunction.LoopDepth;
        mScopes.Leave();
    }

    void checkSwitch(uint32 node) noexcept
    {
        checkStatementAttributes(node);
        const uint32 selector = skipAttributes(firstChild(node));
        if (selector == NO_NODE)
        {
            return;
        }
        const uint32 type = checkExpression(selector, NO_TYPE);
        const SemanticType& shape = getType(type);
        const bool isInteger = shape.Kind == TypeKind::Enum ||
                               (shape.Kind == TypeKind::Scalar && internal::IsIntegerScalar(shape.Scalar) == true);
        if (isError(type) == false && isInteger == false)
        {
            report(DiagnosticCode::InvalidSwitch,
                   selector,
                   ComposeMessage("a switch selector is an integer or an enum"));
        }
        Array<int64> labels;
        ++mFunction.SwitchDepth;
        for (uint32 clause = nextSibling(selector); clause != NO_NODE && mIsFatal == false;
             clause = nextSibling(clause))
        {
            uint32 statement = firstChild(clause);
            if (spellNode(clause) == "case" && statement != NO_NODE)
            {
                const uint32 label = statement;
                statement = nextSibling(statement);
                (void)checkExpression(label, type);
                (void)coerce(label, type, false);
                const IntegerConstant value = mModel.NodeIntegerConstants[label];
                if (value.IsKnown == false)
                {
                    report(DiagnosticCode::InvalidSwitch, label, ComposeMessage("case labels are constants"));
                }
                else
                {
                    for (const int64 previous : labels)
                    {
                        if (previous == value.Value)
                        {
                            report(DiagnosticCode::InvalidSwitch, label, ComposeMessage("this case label repeats"));
                        }
                    }
                    if (labels.TryAdd(value.Value) == false)
                    {
                        mSink.ReportOutOfMemory();
                        mIsFatal = true;
                    }
                }
            }
            if (enterScope() == false)
            {
                break;
            }
            for (; statement != NO_NODE; statement = nextSibling(statement))
            {
                if (getKind(statement) == SyntaxKind::FallthroughStatement && nextSibling(statement) != NO_NODE)
                {
                    report(DiagnosticCode::InvalidSwitch,
                           statement,
                           ComposeMessage("'[[fallthrough]]' must be the last statement of its case"));
                }
                checkStatement(statement);
            }
            mScopes.Leave();
        }
        --mFunction.SwitchDepth;
    }

    void checkReturn(uint32 node) noexcept
    {
        const uint32 value = firstChild(node);
        if (mFunction.Function == NO_SYMBOL)
        {
            return;
        }
        if (value == NO_NODE)
        {
            if (mFunction.ReturnType != TypeTable::VOID_TYPE && isError(mFunction.ReturnType) == false)
            {
                const TypeNameText expected = nameOf(mFunction.ReturnType);
                report(DiagnosticCode::InvalidReturn,
                       node,
                       ComposeMessage("this function returns ", expected.GetView(), "; return a value"));
            }
            return;
        }
        if (mFunction.ReturnType == TypeTable::VOID_TYPE)
        {
            report(DiagnosticCode::InvalidReturn, value, ComposeMessage("a void function returns no value"));
            (void)checkExpression(value, NO_TYPE);
            return;
        }
        (void)checkExpression(value, mFunction.ReturnType);
        (void)coerce(value, mFunction.ReturnType, false);
    }

    void checkAssignment(uint32 node) noexcept
    {
        const uint32 target = firstChild(node);
        const uint32 value = target == NO_NODE ? NO_NODE : nextSibling(target);
        if (target == NO_NODE || value == NO_NODE)
        {
            return;
        }
        const uint32 targetType = checkExpression(target, NO_TYPE);
        (void)requireAssignable(target);
        const std::string_view operation = spellNode(node);
        (void)checkExpression(value, targetType);
        if (operation == "=")
        {
            (void)coerce(value, targetType, true);
            return;
        }
        // `a op= b` checks as `a = a op b`.
        const std::string_view binary = operation.substr(0, operation.size() - 1);
        const uint32 result = typeBinary(node, binary, target, value);
        if (isError(result) == false && isError(targetType) == false && result != targetType)
        {
            reportMismatch(value, targetType, result);
        }
    }

    void checkIncrement(uint32 node) noexcept
    {
        const uint32 target = firstChild(node);
        if (target == NO_NODE)
        {
            return;
        }
        const uint32 type = checkExpression(target, NO_TYPE);
        (void)requireAssignable(target);
        const SemanticType& shape = getType(type);
        if (isError(type) == false && (shape.Kind != TypeKind::Scalar || shape.Scalar == ScalarKind::Bool))
        {
            const TypeNameText found = nameOf(type);
            report(DiagnosticCode::InvalidOperands,
                   node,
                   ComposeMessage("'", spellNode(node), "' needs a numeric scalar, not ", found.GetView()));
        }
    }

    // ----- Expressions ---------------------------------------------------------------------------

    void setConstant(uint32 node, int64 value) noexcept
    {
        mModel.NodeIntegerConstants[node] = IntegerConstant{true, value};
    }

    [[nodiscard]] IntegerConstant getConstant(uint32 node) const noexcept
    {
        return node == NO_NODE ? IntegerConstant{} : mModel.NodeIntegerConstants[node];
    }

    [[nodiscard]] uint32 setType(uint32 node, uint32 type) noexcept
    {
        mModel.NodeTypes[node] = type;
        return type;
    }

    /// Check `node` and record its type. `expected` types designated initializers only.
    [[nodiscard]] uint32 checkExpression(uint32 node, uint32 expected) noexcept
    {
        if (node == NO_NODE || mIsFatal == true)
        {
            return TypeTable::ERROR_TYPE;
        }
        switch (getKind(node))
        {
            case SyntaxKind::Name:
                return setType(node, checkName(node));
            case SyntaxKind::ScopeExpression:
                return setType(node, checkScope(node));
            case SyntaxKind::NumberLiteral:
                return setType(node, checkNumber(node));
            case SyntaxKind::BooleanLiteral:
                setConstant(node, spellNode(node) == "true" ? 1 : 0);
                return setType(node, mTypes.GetScalar(ScalarKind::Bool));
            case SyntaxKind::StringLiteral:
                report(DiagnosticCode::TypeMismatch,
                       node,
                       ComposeMessage("strings appear only in static_assert messages and attributes"));
                return setType(node, TypeTable::ERROR_TYPE);
            case SyntaxKind::ParenthesizedExpression: {
                const uint32 inner = firstChild(node);
                const uint32 type = checkExpression(inner, expected);
                mModel.NodeIntegerConstants[node] = getConstant(inner);
                return setType(node, type);
            }
            case SyntaxKind::UnaryExpression:
                return setType(node, checkUnary(node));
            case SyntaxKind::BinaryExpression: {
                const uint32 left = firstChild(node);
                const uint32 right = left == NO_NODE ? NO_NODE : nextSibling(left);
                (void)checkExpression(left, NO_TYPE);
                (void)checkExpression(right, NO_TYPE);
                return setType(node, typeBinary(node, spellNode(node), left, right));
            }
            case SyntaxKind::ConditionalExpression:
                return setType(node, checkConditional(node, expected));
            case SyntaxKind::CallExpression:
                return setType(node, checkCall(node, expected));
            case SyntaxKind::MemberExpression:
                return setType(node, checkMember(node));
            case SyntaxKind::IndexExpression:
                return setType(node, checkIndex(node));
            case SyntaxKind::InitializerList:
                return setType(node, checkInitializerList(node, expected));
            case SyntaxKind::ConformanceTest:
            case SyntaxKind::ConceptApplication: {
                // A constant bool: true when the types satisfy the test or concept.
                validateConstraint(node, 0);
                const ConstraintValue value = evaluateConstraint(node, 0);
                setConstant(node, value.IsKnown == true && value.Value != 0 ? 1 : 0);
                return setType(node, mTypes.GetScalar(ScalarKind::Bool));
            }
            default:
                return setType(node, TypeTable::ERROR_TYPE);
        }
    }

    [[nodiscard]] bool isZeroLiteral(uint32 node) const noexcept
    {
        return getKind(node) == SyntaxKind::NumberLiteral && spellNode(node) == "0";
    }

    /// Check that `node`'s value may initialize `target`, adapting untyped constants.
    [[nodiscard]] bool coerce(uint32 node, uint32 target, bool isZeroAllowed) noexcept
    {
        if (node == NO_NODE || target == NO_TYPE)
        {
            return true;
        }
        const uint32 source = mModel.NodeTypes[node];
        if (isError(source) == true || isError(target) == true || source == target)
        {
            return true;
        }
        if (source == TypeTable::VOID_TYPE)
        {
            report(DiagnosticCode::VoidValue, node, ComposeMessage("this call returns no value"));
            return false;
        }
        if (isZeroAllowed == true && isZeroLiteral(node) == true && target != TypeTable::VOID_TYPE)
        {
            // The zero rule: the literal 0 zero-fills any type that has a zero value.
            if (getType(target).Kind == TypeKind::TypeParameter)
            {
                report(DiagnosticCode::InvalidZeroInitializer,
                       node,
                       ComposeMessage("a template parameter's type is not known here, so it has no zero value"));
                return false;
            }
            if (isOpaque(target) == true)
            {
                report(DiagnosticCode::InvalidZeroInitializer,
                       node,
                       ComposeMessage("an opaque 'extern slang' type has no zero value"));
                return false;
            }
            (void)setType(node, target);
            return true;
        }
        const SemanticType& goal = getType(target);
        const TypeKind kind = getType(source).Kind;
        if (kind == TypeKind::UntypedInteger || kind == TypeKind::UntypedFloat)
        {
            if (goal.Kind != TypeKind::Scalar)
            {
                const TypeNameText goalName = nameOf(target);
                if (goal.Kind == TypeKind::Vector || goal.Kind == TypeKind::Matrix)
                {
                    report(DiagnosticCode::TypeMismatch,
                           node,
                           ComposeMessage("a constant does not spread into ",
                                          goalName.GetView(),
                                          " implicitly; write ",
                                          goalName.GetView(),
                                          "(value)"),
                           makeWrapFix(node, goalName.GetView()));
                    return false;
                }
                reportMismatch(node, target, source);
                return false;
            }
            if (goal.Scalar == ScalarKind::Bool)
            {
                reportMismatch(node, target, source);
                return false;
            }
            if (kind == TypeKind::UntypedFloat && internal::IsFloatScalar(goal.Scalar) == false)
            {
                const TypeNameText goalName = nameOf(target);
                report(DiagnosticCode::TypeMismatch,
                       node,
                       ComposeMessage("a floating constant does not become ",
                                      goalName.GetView(),
                                      "; write an integer constant"));
                return false;
            }
            const IntegerConstant value = getConstant(node);
            if (kind == TypeKind::UntypedInteger && value.IsKnown == true &&
                fitsScalar(value.Value, goal.Scalar) == false)
            {
                const TypeNameText goalName = nameOf(target);
                report(DiagnosticCode::ConstantOutOfRange,
                       node,
                       ComposeMessage("the constant does not fit ", goalName.GetView(), " exactly"));
                return false;
            }
            (void)setType(node, target);
            return true;
        }
        reportMismatch(node, target, source);
        return false;
    }

    /// True when `scalar` represents the integer `value` exactly.
    [[nodiscard]] static bool fitsScalar(int64 value, ScalarKind scalar) noexcept
    {
        int64 minimum = 0;
        int64 maximum = 0;
        if (GetIntegerRange(scalar, minimum, maximum) == true)
        {
            return value >= minimum && value <= maximum;
        }
        // Exactly representable: the odd part of |value| fits the significand.
        int64 significandLimit = FLOAT32_EXACT_INTEGER;
        if (scalar == ScalarKind::Float16)
        {
            significandLimit = FLOAT16_EXACT_INTEGER;
            if (value > FLOAT16_MAXIMUM || value < -FLOAT16_MAXIMUM)
            {
                return false;
            }
        }
        else if (scalar == ScalarKind::Float64)
        {
            significandLimit = FLOAT64_EXACT_INTEGER;
        }
        if (value == INT64_MINIMUM)
        {
            return true;
        }
        uint64 magnitude = static_cast<uint64>(value < 0 ? -value : value);
        while (magnitude != 0 && (magnitude & 1) == 0)
        {
            magnitude >>= 1;
        }
        return magnitude <= static_cast<uint64>(significandLimit);
    }

    [[nodiscard]] uint32 checkNumber(uint32 node) noexcept
    {
        const std::string_view spelling = spellNode(node);
        const bool isHexadecimal =
            spelling.size() > 2 && spelling[0] == '0' && (spelling[1] == 'x' || spelling[1] == 'X');
        const bool isFloat = isHexadecimal == false && (spelling.find('.') != std::string_view::npos ||
                                                        spelling.find('e') != std::string_view::npos ||
                                                        spelling.find('E') != std::string_view::npos);
        if (isFloat == true)
        {
            return checkFloatLiteral(node, spelling);
        }
        uint64 value = 0;
        if (isHexadecimal == true)
        {
            for (usize i = 2; i < spelling.size(); ++i)
            {
                const char digit = spelling[i];
                uint64 digitValue = HEXADECIMAL_BASE;
                if (digit >= '0' && digit <= '9')
                {
                    digitValue = static_cast<uint64>(digit - '0');
                }
                else if (digit >= 'a' && digit <= 'f')
                {
                    digitValue = static_cast<uint64>(digit - 'a') + HEXADECIMAL_LETTER_VALUE;
                }
                else if (digit >= 'A' && digit <= 'F')
                {
                    digitValue = static_cast<uint64>(digit - 'A') + HEXADECIMAL_LETTER_VALUE;
                }
                if (digitValue == HEXADECIMAL_BASE)
                {
                    return rejectLiteral(node, "is not a hexadecimal literal; LUSL literals take no suffix");
                }
                if (foundation::core::TryMultiply(value, HEXADECIMAL_BASE, value) == false ||
                    foundation::core::TryAdd(value, digitValue, value) == false)
                {
                    value = ~uint64{0};
                    break;
                }
            }
        }
        else
        {
            if (spelling.size() > 1 && spelling[0] == '0')
            {
                return rejectLiteral(node, "looks octal; LUSL has no octal literals");
            }
            const foundation::NumberParseStatus status =
                foundation::ParseUint64(spelling.data(), spelling.size(), value);
            if (status == foundation::NumberParseStatus::OutOfRange)
            {
                value = ~uint64{0};
            }
            else if (status != foundation::NumberParseStatus::Success)
            {
                return rejectLiteral(node, "is not an integer literal; LUSL literals take no suffix");
            }
        }
        if (value > static_cast<uint64>(INT64_MAXIMUM))
        {
            report(DiagnosticCode::ConstantOutOfRange,
                   node,
                   ComposeMessage("'", spelling, "' exceeds the int64 range of integer constants"));
            return TypeTable::ERROR_TYPE;
        }
        setConstant(node, static_cast<int64>(value));
        return TypeTable::UNTYPED_INTEGER_TYPE;
    }

    [[nodiscard]] uint32 rejectLiteral(uint32 node, std::string_view reason) noexcept
    {
        report(DiagnosticCode::InvalidLiteral, node, ComposeMessage("'", spellNode(node), "' ", reason));
        return TypeTable::ERROR_TYPE;
    }

    [[nodiscard]] uint32 checkFloatLiteral(uint32 node, std::string_view spelling) noexcept
    {
        // Validate with the Ludus-owned decimal parser, whose JSON grammar needs a digit on both
        // sides of '.'; LUSL also accepts `.5` and `1.`.
        constexpr usize MAX_FLOAT_LITERAL_BYTES = 1024;
        foundation::StaticString<MAX_FLOAT_LITERAL_BYTES> normalized;
        bool isOk = spelling.size() + 2 <= MAX_FLOAT_LITERAL_BYTES;
        if (isOk == true && spelling.front() == '.')
        {
            isOk = normalized.TryAppend("0") == foundation::StringStatus::Ok;
        }
        for (usize i = 0; i < spelling.size() && isOk == true; ++i)
        {
            isOk = normalized.TryAppend(spelling.substr(i, 1)) == foundation::StringStatus::Ok;
            const bool isDotWithoutDigit =
                spelling[i] == '.' && (i + 1 == spelling.size() || spelling[i + 1] < '0' || spelling[i + 1] > '9');
            if (isOk == true && isDotWithoutDigit == true)
            {
                isOk = normalized.TryAppend("0") == foundation::StringStatus::Ok;
            }
        }
        foundation::float32 value = 0;
        const foundation::NumberParseStatus status =
            isOk == true ? foundation::ParseFloat32(normalized.GetData(), normalized.GetSize(), value)
                         : foundation::NumberParseStatus::TooLong;
        if (status != foundation::NumberParseStatus::Success && status != foundation::NumberParseStatus::OutOfRange)
        {
            return rejectLiteral(node, "is not a floating literal; LUSL literals take no suffix");
        }
        return TypeTable::UNTYPED_FLOAT_TYPE;
    }

    [[nodiscard]] uint32 checkName(uint32 node) noexcept
    {
        const std::string_view name = spellNode(node);
        const uint32 symbol = mScopes.Find(name);
        if (symbol == ScopeTable::UNBOUND)
        {
            if (mTypes.FindBuiltin(name) != NO_TYPE)
            {
                report(DiagnosticCode::TypeMismatch,
                       node,
                       ComposeMessage("'", name, "' is a type; construct a value with ", name, "(...)"));
            }
            else
            {
                report(DiagnosticCode::UnknownName, node, ComposeMessage("'", name, "' is not declared"));
            }
            return TypeTable::ERROR_TYPE;
        }
        const Symbol& declared = mModel.Symbols[symbol];
        mModel.NodeSymbols[node] = symbol;
        switch (declared.Kind)
        {
            case SymbolKind::Variable:
            case SymbolKind::Parameter:
            case SymbolKind::Field:
                if (declared.HasIntegerValue == true)
                {
                    setConstant(node, declared.IntegerValue);
                }
                return declared.Type;
            case SymbolKind::Function:
            case SymbolKind::Intrinsic:
                report(DiagnosticCode::TypeMismatch, node, ComposeMessage("'", name, "' is a function; call it"));
                return TypeTable::ERROR_TYPE;
            case SymbolKind::Space:
                report(DiagnosticCode::TypeMismatch,
                       node,
                       ComposeMessage("'",
                                      name,
                                      "' is a coordinate space; name it in a type, as in float32x3<",
                                      name,
                                      ">"));
                return TypeTable::ERROR_TYPE;
            default:
                report(DiagnosticCode::TypeMismatch, node, ComposeMessage("'", name, "' is a type, not a value"));
                return TypeTable::ERROR_TYPE;
        }
    }

    [[nodiscard]] uint32 checkScope(uint32 node) noexcept
    {
        const uint32 left = firstChild(node);
        const uint32 right = left == NO_NODE ? NO_NODE : nextSibling(left);
        if (left == NO_NODE || right == NO_NODE || getKind(left) != SyntaxKind::Name)
        {
            report(DiagnosticCode::UnsupportedConstruct,
                   node,
                   ComposeMessage("'::' names enumerators of an enum class"));
            return TypeTable::ERROR_TYPE;
        }
        const uint32 parameter = findTemplateParameter(spellNode(left));
        const uint32 bound = findBinding(parameter);
        uint32 owner = parameter != NO_SYMBOL ? parameter : mScopes.Find(spellNode(left));
        if (bound != NO_TYPE && getType(bound).Kind == TypeKind::Struct)
        {
            // A specialization reads the bound struct's constant, a known value.
            owner = getType(bound).Symbol;
        }
        if (owner != ScopeTable::UNBOUND && (mModel.Symbols[owner].Kind == SymbolKind::Struct ||
                                             mModel.Symbols[owner].Kind == SymbolKind::TypeParameter))
        {
            return checkTypeConstant(node, left, right, owner);
        }
        if (owner == ScopeTable::UNBOUND || mModel.Symbols[owner].Kind != SymbolKind::Enum)
        {
            report(DiagnosticCode::UnknownName,
                   left,
                   ComposeMessage("'", spellNode(left), "' is not an enum; '::' names enumerators of an enum class"));
            return TypeTable::ERROR_TYPE;
        }
        mModel.NodeSymbols[left] = owner;
        const Symbol& enumeration = mModel.Symbols[owner];
        for (uint32 i = 0; i < enumeration.MemberCount; ++i)
        {
            const uint32 enumerator = mModel.Members[enumeration.FirstMember + i];
            if (getSymbolName(enumerator) == spellNode(right))
            {
                mModel.NodeSymbols[node] = enumerator;
                mModel.NodeSymbols[right] = enumerator;
                setConstant(node, mModel.Symbols[enumerator].IntegerValue);
                (void)setType(right, enumeration.Type);
                return enumeration.Type;
            }
        }
        report(DiagnosticCode::UnknownMember,
               right,
               ComposeMessage("'", spellNode(left), "' has no enumerator '", spellNode(right), "'"));
        return TypeTable::ERROR_TYPE;
    }

    /// `Struct::NAME` or `T::NAME`: a constant member of a struct, or a constant requirement of a
    /// template parameter's constraints.
    [[nodiscard]] uint32 checkTypeConstant(uint32 node, uint32 left, uint32 right, uint32 owner) noexcept
    {
        mModel.NodeSymbols[left] = owner;
        const Symbol& declared = mModel.Symbols[owner];
        const uint32 constant = declared.Kind == SymbolKind::Struct
                                    ? findStructMember(owner, spellNode(right), SymbolKind::Variable)
                                    : findConstraintMember(declared.Type, spellNode(right), SymbolKind::Variable);
        if (constant == NO_SYMBOL)
        {
            report(DiagnosticCode::UnknownMember,
                   right,
                   ComposeMessage("'", spellNode(left), "' has no constant '", spellNode(right), "'"));
            return TypeTable::ERROR_TYPE;
        }
        mModel.NodeSymbols[node] = constant;
        mModel.NodeSymbols[right] = constant;
        const Symbol& value = mModel.Symbols[constant];
        if (value.HasIntegerValue == true)
        {
            setConstant(node, value.IntegerValue);
        }
        (void)setType(right, value.Type);
        return value.Type;
    }

    [[nodiscard]] uint32 checkUnary(uint32 node) noexcept
    {
        const uint32 operand = firstChild(node);
        const uint32 type = checkExpression(operand, NO_TYPE);
        if (isError(type) == true)
        {
            return TypeTable::ERROR_TYPE;
        }
        const std::string_view operation = spellNode(node);
        const SemanticType& shape = getType(type);
        const bool isInteger = shape.Kind == TypeKind::UntypedInteger ||
                               ((shape.Kind == TypeKind::Scalar || shape.Kind == TypeKind::Vector) &&
                                internal::IsIntegerScalar(shape.Scalar) == true);
        const bool isNumeric =
            isUntyped(type) == true ||
            ((shape.Kind == TypeKind::Scalar || shape.Kind == TypeKind::Vector || shape.Kind == TypeKind::Matrix) &&
             shape.Scalar != ScalarKind::Bool);
        if ((operation == "~" && isInteger == false) || isNumeric == false)
        {
            const TypeNameText found = nameOf(type);
            report(DiagnosticCode::InvalidOperands,
                   node,
                   ComposeMessage("'", operation, "' is not defined for ", found.GetView()));
            return TypeTable::ERROR_TYPE;
        }
        const IntegerConstant value = getConstant(operand);
        if (value.IsKnown == true && isInteger == true)
        {
            if (operation == "-")
            {
                if (value.Value == INT64_MINIMUM)
                {
                    report(DiagnosticCode::ConstantOverflow, node, ComposeMessage("'-' overflows int64"));
                    return TypeTable::ERROR_TYPE;
                }
                foldTyped(node, -value.Value, type);
            }
            else
            {
                foldTyped(node, operation == "~" ? ~value.Value : value.Value, type);
            }
        }
        return type;
    }

    /// Record a folded integer constant, checking it fits a typed result.
    void foldTyped(uint32 node, int64 value, uint32 type) noexcept
    {
        const SemanticType& shape = getType(type);
        if (shape.Kind == TypeKind::Scalar && shape.Scalar != ScalarKind::Bool &&
            fitsScalar(value, shape.Scalar) == false)
        {
            const TypeNameText name = nameOf(type);
            report(DiagnosticCode::ConstantOverflow,
                   node,
                   ComposeMessage("the constant result does not fit ", name.GetView()));
            return;
        }
        setConstant(node, value);
    }

    /// Adapt untyped operands of a binary operation and return the common type, or NO_TYPE when
    /// the operands differ. `isSpreadAllowed` lets a scalar combine with a vector or matrix of its type.
    [[nodiscard]] uint32 unify(uint32 leftNode, uint32 rightNode, bool isSpreadAllowed) noexcept
    {
        const uint32 left = mModel.NodeTypes[leftNode];
        const uint32 right = mModel.NodeTypes[rightNode];
        if (left == right)
        {
            return left;
        }
        const bool isLeftUntyped = isUntyped(left);
        const bool isRightUntyped = isUntyped(right);
        if (isLeftUntyped == true && isRightUntyped == true)
        {
            return getType(left).Kind == TypeKind::UntypedFloat || getType(right).Kind == TypeKind::UntypedFloat
                       ? TypeTable::UNTYPED_FLOAT_TYPE
                       : TypeTable::UNTYPED_INTEGER_TYPE;
        }
        if (isLeftUntyped == true || isRightUntyped == true)
        {
            const uint32 constantNode = isLeftUntyped == true ? leftNode : rightNode;
            const uint32 other = isLeftUntyped == true ? right : left;
            const SemanticType& shape = getType(other);
            if (shape.Kind != TypeKind::Scalar && (isSpreadAllowed == false || shape.Kind == TypeKind::Array ||
                                                   shape.Kind == TypeKind::Struct || shape.Kind == TypeKind::Enum))
            {
                return NO_TYPE;
            }
            if (shape.Kind == TypeKind::Enum || shape.Kind == TypeKind::Struct || shape.Kind == TypeKind::Array)
            {
                return NO_TYPE;
            }
            return coerce(constantNode, mTypes.GetScalar(shape.Scalar), false) == true ? other : TypeTable::ERROR_TYPE;
        }
        const SemanticType& a = getType(left);
        const SemanticType& b = getType(right);
        if (isSpreadAllowed == true && a.Scalar == b.Scalar)
        {
            if (a.Kind == TypeKind::Scalar && (b.Kind == TypeKind::Vector || b.Kind == TypeKind::Matrix))
            {
                return right;
            }
            if (b.Kind == TypeKind::Scalar && (a.Kind == TypeKind::Vector || a.Kind == TypeKind::Matrix))
            {
                return left;
            }
        }
        return NO_TYPE;
    }

    void reportOperands(uint32 node, std::string_view operation, uint32 left, uint32 right) noexcept
    {
        const TypeNameText leftName = nameOf(left);
        const TypeNameText rightName = nameOf(right);
        report(
            DiagnosticCode::InvalidOperands,
            node,
            ComposeMessage("'", operation, "' is not defined for ", leftName.GetView(), " and ", rightName.GetView()));
    }

    /// Type of `left operation right`, folding integer constants.
    [[nodiscard]] uint32 typeBinary(uint32 node, std::string_view operation, uint32 leftNode, uint32 rightNode) noexcept
    {
        if (leftNode == NO_NODE || rightNode == NO_NODE)
        {
            return TypeTable::ERROR_TYPE;
        }
        const uint32 left = mModel.NodeTypes[leftNode];
        const uint32 right = mModel.NodeTypes[rightNode];
        if (isError(left) == true || isError(right) == true)
        {
            return TypeTable::ERROR_TYPE;
        }
        const uint32 boolType = mTypes.GetScalar(ScalarKind::Bool);
        if (operation == "&&" || operation == "||")
        {
            if (isBoolScalar(left) == false || isBoolScalar(right) == false)
            {
                reportOperands(node, operation, left, right);
                return TypeTable::ERROR_TYPE;
            }
            const IntegerConstant a = getConstant(leftNode);
            const IntegerConstant b = getConstant(rightNode);
            if (a.IsKnown == true && b.IsKnown == true)
            {
                const bool isTrue = operation == "&&" ? (a.Value != 0 && b.Value != 0) : (a.Value != 0 || b.Value != 0);
                setConstant(node, isTrue == true ? 1 : 0);
            }
            return boolType;
        }
        if (operation == "*" && (getType(left).Kind == TypeKind::Matrix || getType(right).Kind == TypeKind::Matrix))
        {
            return typeMatrixProduct(node, leftNode, rightNode);
        }
        const bool isComparison = operation == "==" || operation == "!=" || operation == "<" || operation == "<=" ||
                                  operation == ">" || operation == ">=";
        const bool isEquality = operation == "==" || operation == "!=";
        const bool isBitwise =
            operation == "&" || operation == "|" || operation == "^" || operation == "<<" || operation == ">>";
        const uint32 common = unify(leftNode, rightNode, isComparison == false);
        if (common == TypeTable::ERROR_TYPE)
        {
            return TypeTable::ERROR_TYPE;
        }
        if (common == NO_TYPE)
        {
            reportOperands(node, operation, left, right);
            return TypeTable::ERROR_TYPE;
        }
        const SemanticType& shape = getType(common);
        const bool isUntypedInteger = shape.Kind == TypeKind::UntypedInteger;
        const bool isElementwise = shape.Kind == TypeKind::Scalar || shape.Kind == TypeKind::Vector ||
                                   shape.Kind == TypeKind::Matrix || isUntyped(common) == true;
        const bool isBool = isElementwise == true && isUntyped(common) == false && shape.Scalar == ScalarKind::Bool;
        const bool isInteger = isUntypedInteger == true || (isElementwise == true && isUntyped(common) == false &&
                                                            internal::IsIntegerScalar(shape.Scalar) == true);
        bool isDefined = false;
        if (isEquality == true)
        {
            isDefined = isElementwise == true || shape.Kind == TypeKind::Enum;
        }
        else if (isComparison == true)
        {
            isDefined = isElementwise == true && isBool == false && shape.Kind != TypeKind::Matrix;
        }
        else if (isBitwise == true)
        {
            isDefined = isInteger == true;
        }
        else
        {
            isDefined = isElementwise == true && isBool == false;
        }
        if (isDefined == false)
        {
            reportOperands(node, operation, left, right);
            return TypeTable::ERROR_TYPE;
        }
        uint32 result = common;
        if (isComparison == true)
        {
            result = shape.Kind == TypeKind::Vector ? mTypes.GetVector(ScalarKind::Bool, shape.Rows) : boolType;
        }
        foldBinary(node, operation, leftNode, rightNode, result, isInteger);
        return result;
    }

    void foldBinary(uint32 node,
                    std::string_view operation,
                    uint32 leftNode,
                    uint32 rightNode,
                    uint32 result,
                    bool isInteger) noexcept
    {
        const IntegerConstant a = getConstant(leftNode);
        const IntegerConstant b = getConstant(rightNode);
        const bool isBoolResult =
            getType(result).Kind == TypeKind::Scalar && getType(result).Scalar == ScalarKind::Bool;
        if (a.IsKnown == false || b.IsKnown == false || (isInteger == false && isBoolResult == false))
        {
            return;
        }
        if (isBoolResult == true)
        {
            bool isTrue = false;
            if (operation == "==")
            {
                isTrue = a.Value == b.Value;
            }
            else if (operation == "!=")
            {
                isTrue = a.Value != b.Value;
            }
            else if (operation == "<")
            {
                isTrue = a.Value < b.Value;
            }
            else if (operation == "<=")
            {
                isTrue = a.Value <= b.Value;
            }
            else if (operation == ">")
            {
                isTrue = a.Value > b.Value;
            }
            else
            {
                isTrue = a.Value >= b.Value;
            }
            setConstant(node, isTrue == true ? 1 : 0);
            return;
        }
        int64 value = 0;
        bool isRepresentable = true;
        constexpr int64 MAX_SHIFT = 62;
        if (operation == "+")
        {
            isRepresentable = foundation::core::TryAdd(a.Value, b.Value, value);
        }
        else if (operation == "-")
        {
            isRepresentable = foundation::core::TrySubtract(a.Value, b.Value, value);
        }
        else if (operation == "*")
        {
            isRepresentable = foundation::core::TryMultiply(a.Value, b.Value, value);
        }
        else if (operation == "/" || operation == "%")
        {
            if (b.Value == 0)
            {
                report(DiagnosticCode::ConstantOverflow, node, ComposeMessage("the constant divides by zero"));
                return;
            }
            isRepresentable = (a.Value == INT64_MINIMUM && b.Value == -1) == false;
            value = isRepresentable == true ? (operation == "/" ? a.Value / b.Value : a.Value % b.Value) : 0;
        }
        else if (operation == "&")
        {
            value = a.Value & b.Value;
        }
        else if (operation == "|")
        {
            value = a.Value | b.Value;
        }
        else if (operation == "^")
        {
            value = a.Value ^ b.Value;
        }
        else if (operation == "<<" || operation == ">>")
        {
            isRepresentable = b.Value >= 0 && b.Value <= MAX_SHIFT && (operation == ">>" || a.Value >= 0);
            if (isRepresentable == true && operation == "<<")
            {
                isRepresentable = a.Value <= (INT64_MAXIMUM >> b.Value);
            }
            value = isRepresentable == true ? (operation == "<<" ? a.Value << b.Value : a.Value >> b.Value) : 0;
        }
        if (isRepresentable == false)
        {
            report(DiagnosticCode::ConstantOverflow,
                   node,
                   ComposeMessage("the constant '", operation, "' overflows int64"));
            return;
        }
        foldTyped(node, value, result);
    }

    [[nodiscard]] uint32 typeMatrixProduct(uint32 node, uint32 leftNode, uint32 rightNode) noexcept
    {
        const uint32 left = mModel.NodeTypes[leftNode];
        const uint32 right = mModel.NodeTypes[rightNode];
        const SemanticType& a = getType(left);
        const SemanticType& b = getType(right);
        if (a.Kind == TypeKind::Matrix && b.Kind == TypeKind::Matrix && a.Scalar == b.Scalar && a.Columns == b.Rows)
        {
            return mTypes.GetMatrix(a.Scalar, a.Rows, b.Columns);
        }
        if (a.Kind == TypeKind::Matrix && b.Kind == TypeKind::Vector && a.Scalar == b.Scalar && a.Columns == b.Rows)
        {
            return mTypes.GetVector(a.Scalar, a.Rows);
        }
        if (a.Kind == TypeKind::Vector && b.Kind == TypeKind::Matrix)
        {
            report(DiagnosticCode::InvalidOperands,
                   node,
                   ComposeMessage("LUSL uses column vectors; write matrix * vector, or transpose the matrix"));
            return TypeTable::ERROR_TYPE;
        }
        const uint32 common = unify(leftNode, rightNode, true);
        if (common == NO_TYPE || isError(common) == true)
        {
            if (common == NO_TYPE)
            {
                reportOperands(node, "*", left, right);
            }
            return TypeTable::ERROR_TYPE;
        }
        return common;
    }

    [[nodiscard]] uint32 checkConditional(uint32 node, uint32 expected) noexcept
    {
        const uint32 condition = firstChild(node);
        const uint32 whenTrue = condition == NO_NODE ? NO_NODE : nextSibling(condition);
        const uint32 whenFalse = whenTrue == NO_NODE ? NO_NODE : nextSibling(whenTrue);
        requireCondition(condition);
        const uint32 a = checkExpression(whenTrue, expected);
        const uint32 b = checkExpression(whenFalse, expected);
        if (isError(a) == true || isError(b) == true)
        {
            return TypeTable::ERROR_TYPE;
        }
        const uint32 common = unify(whenTrue, whenFalse, false);
        if (isBindingArray(common) == true)
        {
            report(DiagnosticCode::InvalidOperands,
                   node,
                   ComposeMessage("select an element of each binding array before using it"));
            return TypeTable::ERROR_TYPE;
        }
        if (common == NO_TYPE)
        {
            reportOperands(node, "?:", a, b);
            return TypeTable::ERROR_TYPE;
        }
        const IntegerConstant selector = getConstant(condition);
        const IntegerConstant chosen = selector.Value != 0 ? getConstant(whenTrue) : getConstant(whenFalse);
        if (selector.IsKnown == true && chosen.IsKnown == true)
        {
            setConstant(node, chosen.Value);
        }
        return common;
    }

    [[nodiscard]] uint32 checkMember(uint32 node) noexcept
    {
        const uint32 object = firstChild(node);
        const uint32 type = checkExpression(object, NO_TYPE);
        if (isError(type) == true)
        {
            return TypeTable::ERROR_TYPE;
        }
        const std::string_view name = spellNode(node);
        const SemanticType& shape = getType(type);
        if (shape.Kind == TypeKind::Resource)
        {
            const uint32 fieldOrNone = shape.Resource == ResourceKind::ConstantBuffer
                                           ? findMember(getType(shape.Element).Symbol, name, SymbolKind::Field)
                                           : NO_SYMBOL;
            if (fieldOrNone != NO_SYMBOL)
            {
                mModel.NodeSymbols[node] = fieldOrNone;
                return mModel.Symbols[fieldOrNone].Type;
            }
            const TypeNameText typeName = nameOf(type);
            report(DiagnosticCode::UnknownMember,
                   node,
                   ComposeMessage(typeName.GetView(), " has no field '", name, "'"));
            return TypeTable::ERROR_TYPE;
        }
        if (shape.Kind == TypeKind::Struct)
        {
            if (isOpaque(type) == true)
            {
                report(DiagnosticCode::UnknownMember,
                       node,
                       ComposeMessage("an opaque 'extern slang' type has no fields LUSL can see"));
                return TypeTable::ERROR_TYPE;
            }
            const uint32 field = findMember(shape.Symbol, name, SymbolKind::Field);
            if (field != NO_SYMBOL)
            {
                mModel.NodeSymbols[node] = field;
                return mModel.Symbols[field].Type;
            }
            if (findStructMember(shape.Symbol, name, SymbolKind::Function) != NO_SYMBOL)
            {
                report(DiagnosticCode::TypeMismatch, node, ComposeMessage("'", name, "' is a method; call it"));
                return TypeTable::ERROR_TYPE;
            }
        }
        if (shape.Kind == TypeKind::TypeParameter)
        {
            report(DiagnosticCode::UnknownMember,
                   node,
                   ComposeMessage("a template parameter offers only the methods and constants of its constraints"));
            return TypeTable::ERROR_TYPE;
        }
        if (shape.Kind == TypeKind::Scalar || shape.Kind == TypeKind::Vector)
        {
            bool hasRepeat = false;
            const uint32 size = shape.Kind == TypeKind::Scalar ? 1 : shape.Rows;
            if (GetSwizzleMask(name, size, hasRepeat) != 0)
            {
                return mTypes.GetVector(shape.Scalar, static_cast<uint32>(name.size()));
            }
        }
        const TypeNameText typeName = nameOf(type);
        report(DiagnosticCode::UnknownMember,
               node,
               ComposeMessage(typeName.GetView(), " has no member or swizzle '", name, "'"));
        return TypeTable::ERROR_TYPE;
    }

    /// `buffer[i]` with a uint32 index, or `texture[pixel]` of an RWTexture2D with a uint32x2 one.
    [[nodiscard]] uint32 checkResourceIndex(uint32 node, uint32 type, uint32 index, uint32 indexType) noexcept
    {
        const SemanticType& shape = getType(type);
        constexpr uint32 PIXEL_COMPONENTS = 2;
        uint32 expected = NO_TYPE;
        if (shape.Resource == ResourceKind::StructuredBuffer || shape.Resource == ResourceKind::RWStructuredBuffer)
        {
            expected = mTypes.GetScalar(ScalarKind::Uint32);
        }
        else if (shape.Resource == ResourceKind::RWTexture2D)
        {
            expected = mTypes.GetVector(ScalarKind::Uint32, PIXEL_COMPONENTS);
        }
        if (expected == NO_TYPE)
        {
            const TypeNameText found = nameOf(type);
            report(DiagnosticCode::InvalidOperands,
                   node,
                   ComposeMessage(found.GetView(),
                                  " cannot be indexed; read a Texture2D with Load or Sample, and a ConstantBuffer by "
                                  "field"));
            return TypeTable::ERROR_TYPE;
        }
        if (isUntyped(indexType) == true || indexType != expected)
        {
            if (coerce(index, expected, false) == false)
            {
                return TypeTable::ERROR_TYPE;
            }
        }
        return shape.Element;
    }

    [[nodiscard]] uint32 checkIndex(uint32 node) noexcept
    {
        const uint32 object = firstChild(node);
        const uint32 index = object == NO_NODE ? NO_NODE : nextSibling(object);
        const uint32 type = checkExpression(object, NO_TYPE);
        const uint32 indexType = checkExpression(index, NO_TYPE);
        if (isError(type) == true || isError(indexType) == true)
        {
            return TypeTable::ERROR_TYPE;
        }
        if (isResource(type) == true)
        {
            return checkResourceIndex(node, type, index, indexType);
        }
        const SemanticType& indexShape = getType(indexType);
        const bool isIntegerIndex =
            indexShape.Kind == TypeKind::UntypedInteger ||
            (indexShape.Kind == TypeKind::Scalar && internal::IsIntegerScalar(indexShape.Scalar));
        if (isIntegerIndex == false)
        {
            const TypeNameText found = nameOf(indexType);
            report(DiagnosticCode::TypeMismatch,
                   index,
                   ComposeMessage("an index is an integer scalar, not ", found.GetView()));
            return TypeTable::ERROR_TYPE;
        }
        const SemanticType& shape = getType(type);
        uint32 element = NO_TYPE;
        uint32 count = 0;
        if (shape.Kind == TypeKind::Array)
        {
            element = shape.Element;
            count = shape.Count;
        }
        else if (shape.Kind == TypeKind::Vector)
        {
            element = mTypes.GetScalar(shape.Scalar);
            count = shape.Rows;
        }
        else if (shape.Kind == TypeKind::Matrix)
        {
            element = mTypes.GetVector(shape.Scalar, shape.Columns);
            count = shape.Rows;
        }
        if (element == NO_TYPE)
        {
            const TypeNameText found = nameOf(type);
            report(DiagnosticCode::InvalidOperands, node, ComposeMessage(found.GetView(), " cannot be indexed"));
            return TypeTable::ERROR_TYPE;
        }
        const IntegerConstant value = getConstant(index);
        if (isBindingArray(type) == true && value.IsKnown == false)
        {
            report(DiagnosticCode::NotConstant,
                   index,
                   ComposeMessage("use an integer constant to index a binding array"));
            return TypeTable::ERROR_TYPE;
        }
        if (value.IsKnown == true && (value.Value < 0 || value.Value >= static_cast<int64>(count)))
        {
            report(DiagnosticCode::ConstantOutOfRange,
                   index,
                   ComposeMessage("the index is outside 0 to ", uint64{count - 1}));
        }
        if (isUntyped(indexType) == true)
        {
            (void)coerce(index, mTypes.GetScalar(ScalarKind::Uint32), false);
        }
        return element;
    }

    [[nodiscard]] uint32 checkInitializerList(uint32 node, uint32 expected) noexcept
    {
        if (expected == NO_TYPE || getType(expected).Kind != TypeKind::Struct)
        {
            if (expected == NO_TYPE || isError(expected) == false)
            {
                report(DiagnosticCode::InvalidInitializer,
                       node,
                       ComposeMessage("a designated initializer needs a struct target, such as a declared variable"));
            }
            return TypeTable::ERROR_TYPE;
        }
        if (isOpaque(expected) == true)
        {
            report(DiagnosticCode::InvalidInitializer,
                   node,
                   ComposeMessage("an opaque 'extern slang' type cannot be initialized in LUSL"));
            return TypeTable::ERROR_TYPE;
        }
        const uint32 structSymbol = getType(expected).Symbol;
        Array<uint32> seen;
        for (uint32 field = firstChild(node); field != NO_NODE && mIsFatal == false; field = nextSibling(field))
        {
            const std::string_view name = spellNode(field);
            const uint32 member = findMember(structSymbol, name, SymbolKind::Field);
            const uint32 value = firstChild(field);
            if (member == NO_SYMBOL)
            {
                const TypeNameText typeName = nameOf(expected);
                report(DiagnosticCode::InvalidInitializer,
                       field,
                       ComposeMessage(typeName.GetView(), " has no field '", name, "'"));
                (void)checkExpression(value, NO_TYPE);
                continue;
            }
            for (const uint32 previous : seen)
            {
                if (previous == member)
                {
                    report(DiagnosticCode::InvalidInitializer,
                           field,
                           ComposeMessage("'", name, "' is initialized twice"));
                }
            }
            if (seen.TryAdd(member) == false)
            {
                mSink.ReportOutOfMemory();
                mIsFatal = true;
                return TypeTable::ERROR_TYPE;
            }
            mModel.NodeSymbols[field] = member;
            const uint32 fieldType = mModel.Symbols[member].Type;
            (void)setType(field, fieldType);
            (void)checkExpression(value, fieldType);
            (void)coerce(value, fieldType, true);
        }
        return expected;
    }

    // ----- Calls ---------------------------------------------------------------------------------

    [[nodiscard]] uint32 checkCall(uint32 node, uint32 expected) noexcept
    {
        (void)expected;
        const uint32 callee = firstChild(node);
        Array<uint32> arguments;
        Array<internal::ArgumentFacts> facts;
        for (uint32 argument = callee == NO_NODE ? NO_NODE : nextSibling(callee); argument != NO_NODE;
             argument = nextSibling(argument))
        {
            const uint32 value = firstChild(argument);
            internal::ArgumentFacts fact;
            if (getNode(argument).Token != NO_TOKEN)
            {
                fact.Name = spell(getNode(argument).Token);
            }
            if (getKind(value) != SyntaxKind::InitializerList)
            {
                fact.Type = checkExpression(value, NO_TYPE);
                (void)setType(argument, fact.Type);
            }
            if (arguments.TryAdd(argument) == false || facts.TryAdd(fact) == false)
            {
                mSink.ReportOutOfMemory();
                mIsFatal = true;
                return TypeTable::ERROR_TYPE;
            }
        }
        if (arguments.GetSize() > MAX_FUNCTION_PARAMETERS)
        {
            report(DiagnosticCode::CheckerLimit,
                   node,
                   ComposeMessage("a call takes at most ", uint64{MAX_FUNCTION_PARAMETERS}, " arguments"));
            return TypeTable::ERROR_TYPE;
        }
        if (getKind(callee) == SyntaxKind::Name)
        {
            const std::string_view name = spellNode(callee);
            const uint32 builtin = mTypes.FindBuiltin(name);
            if (builtin != NO_TYPE)
            {
                return checkConstruction(node, builtin, arguments, facts);
            }
            const uint32 symbol = mScopes.Find(name);
            if (symbol == ScopeTable::UNBOUND)
            {
                reportUnknownFunction(callee, name, arguments, facts);
                return TypeTable::ERROR_TYPE;
            }
            const Symbol& declared = mModel.Symbols[symbol];
            switch (declared.Kind)
            {
                case SymbolKind::Function:
                    return resolveCall(node, symbol, NO_NODE, arguments, facts);
                case SymbolKind::Intrinsic:
                    return checkIntrinsic(node, symbol, arguments, facts);
                case SymbolKind::Enum:
                    return checkConstruction(node, declared.Type, arguments, facts);
                case SymbolKind::Struct:
                    report(DiagnosticCode::InvalidConstruction,
                           callee,
                           ComposeMessage("build a struct with a designated initializer: { .Field = value }"));
                    return TypeTable::ERROR_TYPE;
                default:
                    report(DiagnosticCode::NotCallable, callee, ComposeMessage("'", name, "' is not a function"));
                    return TypeTable::ERROR_TYPE;
            }
        }
        if (getKind(callee) == SyntaxKind::MemberExpression)
        {
            const uint32 object = firstChild(callee);
            const uint32 objectType = checkExpression(object, NO_TYPE);
            if (isError(objectType) == true)
            {
                return TypeTable::ERROR_TYPE;
            }
            const SemanticType& shape = getType(objectType);
            if (shape.Kind == TypeKind::Resource)
            {
                return checkResourceMethod(node, callee, objectType, arguments, facts);
            }
            uint32 method = NO_SYMBOL;
            if (shape.Kind == TypeKind::Struct && isOpaque(objectType) == false)
            {
                method = findStructMember(shape.Symbol, spellNode(callee), SymbolKind::Function);
            }
            else if (shape.Kind == TypeKind::TypeParameter)
            {
                // A template parameter offers the methods its constraints require.
                method = findConstraintMember(objectType, spellNode(callee), SymbolKind::Function);
            }
            if (method == NO_SYMBOL)
            {
                const TypeNameText typeName = nameOf(objectType);
                report(DiagnosticCode::UnknownMember,
                       callee,
                       ComposeMessage(typeName.GetView(), " has no method '", spellNode(callee), "'"));
                return TypeTable::ERROR_TYPE;
            }
            return resolveCall(node, method, object, arguments, facts);
        }
        report(DiagnosticCode::NotCallable,
               callee == NO_NODE ? node : callee,
               ComposeMessage("this is not a function"));
        return TypeTable::ERROR_TYPE;
    }

    // The HLSL repairs below target the habits beginner Unity/HLSL material teaches first: `mul` for
    // matrix products, `fixed` precision types and `tex2D` reads. Thanks to Ronja, "HLSL", Ronja's
    // Tutorials, 21 March 2018, sections on types, matrices and textures
    // (https://www.ronja-tutorials.com/post/002-hlsl/). Ludus keeps its own column-vector `*` and
    // separate texture/sampler model; the repairs translate into those rather than adding aliases.
    /// Report a call of an undeclared function, with the LUSL repair for a Slang or HLSL spelling.
    void reportUnknownFunction(uint32 callee,
                               std::string_view name,
                               const Array<uint32>& arguments,
                               const Array<internal::ArgumentFacts>& facts) noexcept
    {
        if (name == "isfinite" || name == "isnan" || name == "isinf")
        {
            reportFloatClassification(callee, name, facts);
            return;
        }
        if (name == "mul")
        {
            reportMatrixProductCall(callee, arguments, facts);
            return;
        }
        if (tryReportFixedPointType(callee, name) == true)
        {
            return;
        }
        const bool isLegacyTextureRead = name.starts_with("tex1D") == true || name.starts_with("tex2D") == true ||
                                         name.starts_with("tex3D") == true || name.starts_with("texCUBE") == true;
        if (isLegacyTextureRead == true)
        {
            report(DiagnosticCode::UnknownName,
                   callee,
                   ComposeMessage("'",
                                  name,
                                  "' is not declared; read a texture binding with texture.Sample(sampler, uv), or "
                                  "texture.SampleLevel(sampler, uv, level) for an explicit level"));
            return;
        }
        report(DiagnosticCode::UnknownName, callee, ComposeMessage("'", name, "' is not declared"));
    }

    /// Whether `node` binds tighter than `*`, so it stays one operand when the product is spelled `a * b`.
    [[nodiscard]] bool isPostfixOperand(uint32 node) const noexcept
    {
        const SyntaxKind kind = getKind(node);
        return kind == SyntaxKind::Name || kind == SyntaxKind::ScopeExpression || kind == SyntaxKind::NumberLiteral ||
               kind == SyntaxKind::ParenthesizedExpression || kind == SyntaxKind::CallExpression ||
               kind == SyntaxKind::MemberExpression || kind == SyntaxKind::IndexExpression;
    }

    /// Report HLSL's `mul(a, b)`. LUSL spells the linear-algebra product `a * b` with column vectors
    /// (docs/architecture/shading-language.md#matrices-and-coordinate-spaces), so `mul(matrix, vector)`,
    /// `mul(matrix, matrix)` and a scalar operand keep their meaning as `(a * b)`; two vectors are `dot(a, b)`;
    /// and HLSL's row-vector `mul(vector, matrix)` is `transpose(matrix) * vector`.
    void reportMatrixProductCall(uint32 callee,
                                 const Array<uint32>& arguments,
                                 const Array<internal::ArgumentFacts>& facts) noexcept
    {
        const bool hasTwoOperands = arguments.GetSize() == 2 && facts.GetSize() == 2 && facts[0].Name.empty() == true &&
                                    facts[1].Name.empty() == true && facts[0].Type != NO_TYPE &&
                                    facts[1].Type != NO_TYPE && isError(facts[0].Type) == false &&
                                    isError(facts[1].Type) == false;
        if (hasTwoOperands == false)
        {
            report(DiagnosticCode::UnknownName,
                   callee,
                   ComposeMessage("'mul' is not declared; LUSL writes the linear-algebra product as matrix * vector"));
            return;
        }
        const TypeKind left = getType(facts[0].Type).Kind;
        const TypeKind right = getType(facts[1].Type).Kind;
        internal::FixBuilder fix(mRequest, mInput);
        if (left == TypeKind::Vector && right == TypeKind::Vector)
        {
            fix.Replace(getNode(callee).Token, "dot");
            report(DiagnosticCode::UnknownName,
                   callee,
                   ComposeMessage("'mul' is not declared; the product of two vectors is dot(a, b)"),
                   fix.GetFix());
            return;
        }
        if (left == TypeKind::Vector && right == TypeKind::Matrix)
        {
            report(DiagnosticCode::UnknownName,
                   callee,
                   ComposeMessage("'mul' is not declared; LUSL uses column vectors, so HLSL's mul(vector, matrix) is "
                                  "transpose(matrix) * vector"));
            return;
        }
        const uint32 comma = getNode(arguments[0]).LastToken + 1;
        const bool canRewrite = isPostfixOperand(firstChild(arguments[0])) == true &&
                                isPostfixOperand(firstChild(arguments[1])) == true && spell(comma) == ",";
        if (canRewrite == true)
        {
            fix.Remove(getNode(callee).Token);
            fix.Replace(comma, " *");
        }
        report(DiagnosticCode::UnknownName,
               callee,
               ComposeMessage("'mul' is not declared; LUSL writes the linear-algebra product with *, as (a * b)"),
               canRewrite == true ? fix.GetFix() : DiagnosticFix{});
    }

    /// Report HLSL's `fixed` family (`fixed`, `fixed4`, `fixed3x3`) at `node`, a type or the callee of a
    /// construction, offering the float32 spelling. Returns false when `name` is not one of them.
    [[nodiscard]] bool tryReportFixedPointType(uint32 node, std::string_view name) noexcept
    {
        constexpr std::string_view FIXED_POINT_PREFIX = "fixed";
        if (name.starts_with(FIXED_POINT_PREFIX) == false)
        {
            return false;
        }
        TypeNameText replacement;
        const bool isSpelled =
            replacement.TryAppend("float") == foundation::StringStatus::Ok &&
            replacement.TryAppend(name.substr(FIXED_POINT_PREFIX.size())) == foundation::StringStatus::Ok;
        if (isSpelled == false || mTypes.FindBuiltin(replacement.GetView()) == NO_TYPE)
        {
            return false;
        }
        const SyntaxNode& spelled = getNode(node);
        const bool isOneToken = spelled.FirstToken == spelled.LastToken;
        internal::FixBuilder fix(mRequest, mInput);
        if (isOneToken == true)
        {
            fix.Replace(spelled.Token, replacement.GetView());
        }
        report(DiagnosticCode::UnknownType,
               node,
               ComposeMessage("'",
                              name,
                              "' is not a type; LUSL has no fixed-point type: use ",
                              replacement.GetView(),
                              ", or the half form where the target profile has float16"),
               isOneToken == true ? fix.GetFix() : DiagnosticFix{});
        return true;
    }

    /// Report a type name that is not declared, with the LUSL type for an HLSL spelling.
    void reportUnknownType(uint32 node, std::string_view name) noexcept
    {
        if (tryReportFixedPointType(node, name) == true)
        {
            return;
        }
        if (name == "sampler1D" || name == "sampler2D" || name == "sampler3D" || name == "samplerCUBE")
        {
            report(DiagnosticCode::UnknownType,
                   node,
                   ComposeMessage("'",
                                  name,
                                  "' is not a type; LUSL separates textures and samplers: declare a texture such as "
                                  "Texture2D<float32x4> and a SamplerState"));
            return;
        }
        report(DiagnosticCode::UnknownType, node, ComposeMessage("'", name, "' is not a type"));
    }

    void reportFloatClassification(uint32 callee,
                                   std::string_view name,
                                   const Array<internal::ArgumentFacts>& facts) noexcept
    {
        const std::string_view repair = name == "isfinite" ? "IsFiniteBits"
                                        : name == "isnan"  ? "IsNanBits"
                                                           : "IsInfBits";
        internal::FixBuilder fix(mRequest, mInput);
        const bool isScalarFloat = facts.GetSize() == 1 && facts[0].Type == mTypes.GetScalar(ScalarKind::Float32);
        if (isScalarFloat == true)
        {
            fix.Replace(getNode(callee).Token, repair);
        }
        report(DiagnosticCode::UnknownName,
               callee,
               ComposeMessage("Metal fast math can fold '",
                              name,
                              "'; include FoundationMath's foundation_math.luslh and use ",
                              repair,
                              " on each float32 component"),
               isScalarFloat == true ? fix.GetFix() : DiagnosticFix{});
    }

    /// Validate positional texture and buffer operations against their resource kind and shape.
    [[nodiscard]] uint32 checkResourceMethod(uint32 node,
                                             uint32 callee,
                                             uint32 objectType,
                                             const Array<uint32>& arguments,
                                             const Array<internal::ArgumentFacts>& facts) noexcept
    {
        const SemanticType shape = getType(objectType);
        const ResourceKind kind = shape.Resource;
        const std::string_view name = spellNode(callee);
        if (name == "GetDimensions" &&
            (internal::GetTextureSizeWidth(kind) != 0 || kind == ResourceKind::StructuredBuffer ||
             kind == ResourceKind::RWStructuredBuffer))
        {
            return checkDimensions(node, kind, arguments);
        }

        constexpr uint32 GATHER_COMPONENTS = 4;
        constexpr usize MAX_RESOURCE_ARGUMENTS = 3;
        const uint32 sampleWidth = internal::GetTextureSampleWidth(kind);
        const bool isCompare = name == "SampleCmp" && kind == ResourceKind::DepthTexture2D;
        const bool isSample = (name == "Sample" || name == "SampleLevel") && sampleWidth != 0;
        const bool isGather =
            name == "Gather" && (kind == ResourceKind::Texture2D || kind == ResourceKind::Texture2DArray ||
                                 kind == ResourceKind::TextureCube);
        const bool isLoad = name == "Load" && sampleWidth != 0 && kind != ResourceKind::TextureCube;
        foundation::StaticArray<uint32, MAX_RESOURCE_ARGUMENTS> expected{};
        uint32 result = shape.Element;
        usize count = 0;
        if (isSample == true || isGather == true || isCompare == true)
        {
            const ResourceKind samplerKind =
                isCompare == true ? ResourceKind::ComparisonSampler : ResourceKind::Sampler;
            const internal::TypeOutcome outcome = mTypes.TryGetResource(samplerKind, NO_TYPE, expected[0]);
            if (outcome != internal::TypeOutcome::Ok)
            {
                return failType(outcome, node);
            }
            expected[1] = mTypes.GetVector(ScalarKind::Float32, isCompare == true ? 2 : sampleWidth);
            expected[2] = mTypes.GetScalar(ScalarKind::Float32);
            count = name == "SampleLevel" || isCompare == true ? MAX_RESOURCE_ARGUMENTS : 2;
            if (isGather == true)
            {
                result = mTypes.GetVector(getType(shape.Element).Scalar, GATHER_COMPONENTS);
            }
            else if (isCompare == true)
            {
                result = expected[2];
            }
        }
        else if (isLoad == true)
        {
            expected[0] = mTypes.GetVector(ScalarKind::Int32, sampleWidth + 1);
            count = 1;
        }
        else
        {
            const TypeNameText typeName = nameOf(objectType);
            report(DiagnosticCode::UnknownMember,
                   callee,
                   ComposeMessage(typeName.GetView(),
                                  " has no operation '",
                                  name,
                                  name == "SampleCmp" ? "'; declare a DepthTexture2D and pass a SamplerComparisonState"
                                                      : "'; use a resource type that supports this operation"));
            return TypeTable::ERROR_TYPE;
        }
        if (rejectMarks(node, arguments, "resource operations") == false)
        {
            return TypeTable::ERROR_TYPE;
        }
        if (arguments.GetSize() != count)
        {
            report(DiagnosticCode::NoMatchingOverload,
                   node,
                   ComposeMessage("'", name, "' takes ", uint64{count}, " arguments"));
            return TypeTable::ERROR_TYPE;
        }
        bool isValid = true;
        for (usize i = 0; i < count; ++i)
        {
            const uint32 value = firstChild(arguments[i]);
            const bool isSamplerMismatch =
                isError(facts[i].Type) == false && isResource(expected[i]) == true && facts[i].Type != expected[i];
            if (isSamplerMismatch == true)
            {
                reportMismatch(value, expected[i], facts[i].Type);
            }
            const bool isArgumentValid = isError(facts[i].Type) == false && isSamplerMismatch == false &&
                                         coerce(value, expected[i], false) == true;
            isValid = isValid == true && isArgumentValid == true;
        }
        if (isValid == false)
        {
            return TypeTable::ERROR_TYPE;
        }
        mModel.NodeCallKinds[node] = CallKind::ResourceMethod;
        return result;
    }

    /// `resource.GetDimensions()`: level-zero extents of a texture or the element count of a buffer.
    [[nodiscard]] uint32 checkDimensions(uint32 node, ResourceKind kind, const Array<uint32>& arguments) noexcept
    {
        if (arguments.IsEmpty() == false)
        {
            report(DiagnosticCode::NoMatchingOverload,
                   node,
                   ComposeMessage("'GetDimensions' takes no arguments; it returns the size by value"));
            return TypeTable::ERROR_TYPE;
        }
        mModel.NodeCallKinds[node] = CallKind::ResourceMethod;
        const uint32 width = internal::GetTextureSizeWidth(kind);
        return width == 0 ? mTypes.GetScalar(ScalarKind::Uint32) : mTypes.GetVector(ScalarKind::Uint32, width);
    }

    [[nodiscard]] bool rejectMarks(uint32 node, const Array<uint32>& arguments, std::string_view what) noexcept
    {
        for (const uint32 argument : arguments)
        {
            if (getNode(argument).Token != NO_TOKEN || getNode(argument).Direction != ParameterDirection::Unmarked ||
                getKind(firstChild(argument)) == SyntaxKind::InitializerList)
            {
                report(DiagnosticCode::InvalidConstruction,
                       argument,
                       ComposeMessage(what, " take positional values without names, marks or initializer lists"));
                (void)node;
                return false;
            }
        }
        return true;
    }

    // ----- Atomics -------------------------------------------------------------------------------

    /// How an atomic destination is stored.
    enum class AtomicStorage : foundation::uint8
    {
        /// Not valid storage for an atomic operation; reported.
        Invalid,
        /// A `groupshared` variable or RWStructuredBuffer binding declared in LUSL; lowered to
        /// `Atomic<T>` storage.
        Lusl,
        /// Storage an `extern slang` block declares; lowered to Slang's `Interlocked` functions.
        Extern,
    };

    /// @brief An `Interlocked` call: `InterlockedAdd(destination, value)`, with an `out` original
    /// value last where the operation offers one. The destination is an `int32` or `uint32`
    /// element of an RWStructuredBuffer or `groupshared` variable; it is updated in place, so it
    /// takes no mark.
    [[nodiscard]] uint32 checkAtomic(uint32 node,
                                     uint32 symbol,
                                     const Array<uint32>& arguments,
                                     const Array<internal::ArgumentFacts>& facts) noexcept
    {
        const internal::IntrinsicSpelling& intrinsic = internal::INTRINSICS[symbol];
        AtomicArguments slots{};
        if (bindAtomicArguments(node, intrinsic, arguments, slots) == false)
        {
            return TypeTable::ERROR_TYPE;
        }
        for (usize i = 0; i < arguments.GetSize(); ++i)
        {
            if (getKind(firstChild(arguments[i])) == SyntaxKind::InitializerList)
            {
                report(DiagnosticCode::InvalidAtomic,
                       arguments[i],
                       ComposeMessage("'", intrinsic.Name, "' takes values, not initializer lists"));
                return TypeTable::ERROR_TYPE;
            }
            if (isError(facts[i].Type) == true)
            {
                return TypeTable::ERROR_TYPE;
            }
        }
        const uint32 leading = internal::GetAtomicArgumentCount(intrinsic.Family, false);
        const bool hasOriginal = leading < slots.GetSize() && slots[leading] != NO_NODE;
        const uint32 destination = firstChild(slots[0]);
        const uint32 type = mModel.NodeTypes[destination];
        if (checkAtomicForms(intrinsic, arguments, hasOriginal) == false)
        {
            return TypeTable::ERROR_TYPE;
        }
        const SemanticType& shape = getType(type);
        if (shape.Kind != TypeKind::Scalar || (shape.Scalar != ScalarKind::Int32 && shape.Scalar != ScalarKind::Uint32))
        {
            const TypeNameText found = nameOf(type);
            report(DiagnosticCode::InvalidAtomic,
                   destination,
                   ComposeMessage("'", intrinsic.Name, "' updates an int32 or uint32 value, found ", found.GetView()));
            return TypeTable::ERROR_TYPE;
        }
        if (requireAssignable(destination) == false)
        {
            return TypeTable::ERROR_TYPE;
        }
        uint32 root = NO_SYMBOL;
        const AtomicStorage storage = classifyAtomicDestination(destination, intrinsic.Name, root);
        if (storage == AtomicStorage::Invalid)
        {
            return TypeTable::ERROR_TYPE;
        }
        bool isValid = true;
        for (uint32 i = 1; i < leading; ++i)
        {
            const uint32 value = firstChild(slots[i]);
            isValid = coerce(value, type, false) == true && isValid == true;
            (void)setType(slots[i], mModel.NodeTypes[value]);
        }
        if (hasOriginal == true && checkAtomicOriginal(slots[leading], type, intrinsic.Name) == false)
        {
            isValid = false;
        }
        if (isValid == false)
        {
            return TypeTable::ERROR_TYPE;
        }
        (void)setType(slots[0], type);
        if (storage == AtomicStorage::Lusl)
        {
            mModel.Symbols[root].IsAtomic = true;
        }
        mModel.NodeSymbols[node] = symbol;
        mModel.NodeCallKinds[node] = CallKind::Atomic;
        return TypeTable::VOID_TYPE;
    }

    /// The argument that binds each position of an atomic call, NO_NODE where none does.
    using AtomicArguments = foundation::StaticArray<uint32, internal::MAX_ATOMIC_ARGUMENTS>;

    /// Bind the arguments of an atomic call by position, then by label (GetAtomicArgumentName).
    [[nodiscard]] bool bindAtomicArguments(uint32 node,
                                           const internal::IntrinsicSpelling& intrinsic,
                                           const Array<uint32>& arguments,
                                           AtomicArguments& outSlots) noexcept
    {
        const internal::AtomicOriginal original = internal::GetAtomicOriginal(intrinsic.Family);
        const uint32 required =
            internal::GetAtomicArgumentCount(intrinsic.Family, original == internal::AtomicOriginal::Required);
        const uint32 most =
            internal::GetAtomicArgumentCount(intrinsic.Family, original != internal::AtomicOriginal::None);
        for (uint32& slot : outSlots)
        {
            slot = NO_NODE;
        }
        bool hasNamed = false;
        for (usize i = 0; i < arguments.GetSize(); ++i)
        {
            const uint32 argument = arguments[i];
            const bool isNamed = getNode(argument).Binding != ArgumentBinding::Positional;
            hasNamed = hasNamed == true || isNamed == true;
            uint32 position = isNamed == true ? 0 : static_cast<uint32>(i);
            while (isNamed == true && position < most &&
                   internal::GetAtomicArgumentName(intrinsic.Family, position) != spell(getNode(argument).Token))
            {
                ++position;
            }
            if (position >= most && isNamed == true)
            {
                reportArgument(DiagnosticCode::UnknownNamedArgument,
                               argument,
                               ComposeMessage("'",
                                              intrinsic.Name,
                                              "' has no argument '",
                                              spell(getNode(argument).Token),
                                              "'; it takes ",
                                              describeAtomicArguments(intrinsic.Family)));
                return false;
            }
            if (position >= most)
            {
                break;
            }
            if (outSlots[position] != NO_NODE)
            {
                reportArgument(DiagnosticCode::DuplicateArgument,
                               argument,
                               ComposeMessage("this argument binds '",
                                              spell(getNode(argument).Token),
                                              "' of '",
                                              intrinsic.Name,
                                              "', which is already bound; remove one of them"));
                return false;
            }
            outSlots[position] = argument;
            mModel.NodeParameters[argument] = position;
        }
        uint32 missing = 0;
        while (missing < required && outSlots[missing] != NO_NODE)
        {
            ++missing;
        }
        if (missing == required && arguments.GetSize() <= most)
        {
            return true;
        }
        if (hasNamed == true && missing < required)
        {
            const std::string_view name = internal::GetAtomicArgumentName(intrinsic.Family, missing);
            const bool isOriginal = missing == internal::GetAtomicArgumentCount(intrinsic.Family, false);
            report(DiagnosticCode::MissingArgument,
                   node,
                   ComposeMessage("'",
                                  intrinsic.Name,
                                  "' needs a value for '",
                                  name,
                                  "'; add '",
                                  name,
                                  isOriginal == true ? " => value'" : " = value'"));
            return false;
        }
        const std::string_view values = internal::GetAtomicOperandCount(intrinsic.Family) == 1
                                            ? "a destination and a value"
                                            : "a destination, a compare value and a value";
        const std::string_view last = original == internal::AtomicOriginal::Required   ? ", then "
                                      : original == internal::AtomicOriginal::Optional ? ", then an optional "
                                                                                       : "";
        const std::string_view form = original == internal::AtomicOriginal::None        ? ""
                                      : mOptions.Arguments == ArgumentRule::Directional ? "'original => value'"
                                                                                        : "'out original'";
        report(DiagnosticCode::NoMatchingOverload,
               node,
               ComposeMessage("'", intrinsic.Name, "' takes ", values, last, form));
        return false;
    }

    /// The labels of an atomic family, as a message lists them.
    [[nodiscard]] static std::string_view describeAtomicArguments(internal::IntrinsicFamily family) noexcept
    {
        switch (family)
        {
            case internal::IntrinsicFamily::AtomicUpdate:
            case internal::IntrinsicFamily::AtomicExchange:
                return "destination, value and original";
            case internal::IntrinsicFamily::AtomicCompareExchange:
                return "destination, compare, value and original";
            default:
                return "destination, compare and value";
        }
    }

    /// @brief Check how the bound arguments of an atomic call are written.
    ///
    /// The destination and the values are inputs: the destination names shared storage that is updated
    /// in place, never copied in or out, so it takes `=` and no mark. Only a form with an original
    /// value has a writable parameter.
    [[nodiscard]] bool checkAtomicForms(const internal::IntrinsicSpelling& intrinsic,
                                        const Array<uint32>& arguments,
                                        bool hasOriginal) noexcept
    {
        bool isValid = true;
        const uint32 original = internal::GetAtomicArgumentCount(intrinsic.Family, false);
        for (usize i = 0; i < arguments.GetSize(); ++i)
        {
            const uint32 argument = arguments[i];
            const uint32 position = mModel.NodeParameters[argument];
            const ParameterContract contract{internal::GetAtomicArgumentName(intrinsic.Family, position),
                                             position == original ? ParameterDirection::Out : ParameterDirection::In};
            const SyntaxNode& syntax = getNode(argument);
            if (position == 0 && syntax.Direction != ParameterDirection::Unmarked)
            {
                const bool isOperator =
                    syntax.Binding == ArgumentBinding::Output || syntax.Binding == ArgumentBinding::Update;
                reportArgument(DiagnosticCode::InvalidAtomic,
                               argument,
                               ComposeMessage("the destination of '",
                                              intrinsic.Name,
                                              "' is updated in place, not copied; ",
                                              isOperator == true ? "write 'destination = value'" : "remove the mark"),
                               isOperator == true ? makeBindingFix(argument, contract)
                                                  : makeMarkFix(argument, contract));
                isValid = false;
                continue;
            }
            const bool isLastPositional =
                i + 1 == arguments.GetSize() || getNode(arguments[i + 1]).Binding != ArgumentBinding::Positional;
            isValid = checkArgumentForm(argument, contract, hasOriginal, isLastPositional) == true && isValid == true;
        }
        return isValid;
    }

    /// The `original` argument of an atomic call: assignable, of the destination's type.
    [[nodiscard]] bool checkAtomicOriginal(uint32 argument, uint32 type, std::string_view intrinsic) noexcept
    {
        const uint32 value = firstChild(argument);
        if (requireAssignable(value) == false)
        {
            return false;
        }
        if (mModel.NodeTypes[value] != type)
        {
            const TypeNameText expected = nameOf(type);
            const TypeNameText found = nameOf(mModel.NodeTypes[value]);
            report(DiagnosticCode::InvalidAtomic,
                   value,
                   ComposeMessage("the original value of '",
                                  intrinsic,
                                  "' is ",
                                  expected.GetView(),
                                  ", like its destination; found ",
                                  found.GetView()));
            return false;
        }
        (void)setType(argument, type);
        return true;
    }

    /// @brief Classify the destination of an atomic call and report invalid storage.
    ///
    /// LUSL storage must be a `groupshared` scalar or array element (`total`, `bins[i]`) or an
    /// element of an RWStructuredBuffer binding of `int32` or `uint32` (`counters[i]`), so lowering
    /// can declare it `Atomic<T>`. Storage an `extern slang` block declares may be reached through
    /// fields and components, as Slang's `Interlocked` functions allow.
    [[nodiscard]] AtomicStorage
    classifyAtomicDestination(uint32 destination, std::string_view intrinsic, uint32& outRoot) noexcept
    {
        uint32 current = destination;
        uint32 indexSteps = 0;
        uint32 otherSteps = 0;
        uint32 resourceSteps = 0;
        while (getKind(current) == SyntaxKind::IndexExpression || getKind(current) == SyntaxKind::MemberExpression ||
               getKind(current) == SyntaxKind::ParenthesizedExpression)
        {
            const uint32 base = firstChild(current);
            if (getKind(current) == SyntaxKind::IndexExpression)
            {
                ++indexSteps;
                resourceSteps = isResource(mModel.NodeTypes[base]) == true ? indexSteps + otherSteps : resourceSteps;
            }
            else if (getKind(current) == SyntaxKind::MemberExpression)
            {
                ++otherSteps;
            }
            current = base;
        }
        const uint32 root = getKind(current) == SyntaxKind::Name ? mModel.NodeSymbols[current] : NO_SYMBOL;
        outRoot = root;
        const Symbol* declaredOrNull = root == NO_SYMBOL ? nullptr : &mModel.Symbols[root];
        const bool isGroupshared = declaredOrNull != nullptr && declaredOrNull->Kind == SymbolKind::Variable &&
                                   declaredOrNull->IsGroupshared == true;
        const bool isBuffer = declaredOrNull != nullptr && declaredOrNull->Kind == SymbolKind::Variable &&
                              isResource(declaredOrNull->Type) == true &&
                              getType(declaredOrNull->Type).Resource == ResourceKind::RWStructuredBuffer &&
                              (declaredOrNull->Slot != NO_LOCATION || declaredOrNull->IsExtern == true);
        if ((isGroupshared == true || isBuffer == true) && declaredOrNull->IsExtern == true)
        {
            return AtomicStorage::Extern;
        }
        // A LUSL buffer element is the buffer's own index, the outermost step of the path.
        const bool isLuslBufferElement = isBuffer == true && otherSteps == 0 && indexSteps == 1 && resourceSteps == 1;
        const bool isLuslGroupshared = isGroupshared == true && otherSteps == 0;
        if (isLuslBufferElement == true || isLuslGroupshared == true)
        {
            return AtomicStorage::Lusl;
        }
        if (isBuffer == true || isGroupshared == true)
        {
            report(DiagnosticCode::InvalidAtomic,
                   destination,
                   ComposeMessage("'",
                                  intrinsic,
                                  "' updates a whole element of LUSL atomic storage, which lowering declares "
                                  "Atomic<T>; declare an RWStructuredBuffer<uint32> or a groupshared uint32 "
                                  "array, not fields or components"));
            return AtomicStorage::Invalid;
        }
        report(DiagnosticCode::InvalidAtomic,
               destination,
               ComposeMessage("'",
                              intrinsic,
                              "' updates shared memory: an element of an RWStructuredBuffer binding or a "
                              "groupshared variable; a local value needs no atomic operation"));
        return AtomicStorage::Invalid;
    }

    [[nodiscard]] uint32 checkIntrinsic(uint32 node,
                                        uint32 symbol,
                                        const Array<uint32>& arguments,
                                        const Array<internal::ArgumentFacts>& facts) noexcept
    {
        if (internal::IsAtomicFamily(internal::INTRINSICS[symbol].Family) == true)
        {
            return checkAtomic(node, symbol, arguments, facts);
        }
        if (rejectMarks(node, arguments, "built-in functions") == false)
        {
            return TypeTable::ERROR_TYPE;
        }
        foundation::StaticArray<uint32, MAX_FUNCTION_PARAMETERS> types{};
        for (usize i = 0; i < facts.GetSize(); ++i)
        {
            types[i] = facts[i].Type;
        }
        const internal::IntrinsicSpelling& intrinsic = internal::INTRINSICS[symbol];
        uint32 operand = NO_TYPE;
        uint32 result = NO_TYPE;
        if (internal::ResolveIntrinsic(intrinsic.Family,
                                       mTypes,
                                       foundation::BorrowedView<const uint32>(types.GetData(), facts.GetSize()),
                                       operand,
                                       result) == false)
        {
            report(DiagnosticCode::NoMatchingOverload,
                   node,
                   ComposeMessage("'",
                                  intrinsic.Name,
                                  "' does not accept these arguments; it takes ",
                                  uint64{internal::GetIntrinsicArity(intrinsic.Family)},
                                  " of matching type"));
            return TypeTable::ERROR_TYPE;
        }
        const bool isBitcast = intrinsic.Family == internal::IntrinsicFamily::BitcastToUint ||
                               intrinsic.Family == internal::IntrinsicFamily::BitcastToInt ||
                               intrinsic.Family == internal::IntrinsicFamily::BitcastToFloat ||
                               intrinsic.Family == internal::IntrinsicFamily::Transpose;
        // Element-wise families accept scalars beside vectors, as the arithmetic operators do.
        const bool isSpreadAllowed = intrinsic.Family == internal::IntrinsicFamily::NumericBinary ||
                                     intrinsic.Family == internal::IntrinsicFamily::FloatBinary ||
                                     intrinsic.Family == internal::IntrinsicFamily::NumericTernary ||
                                     intrinsic.Family == internal::IntrinsicFamily::FloatTernary ||
                                     intrinsic.Family == internal::IntrinsicFamily::Select;
        const uint32 elementScalar = isError(operand) == true ? operand : mTypes.GetScalar(getType(operand).Scalar);
        for (usize i = 0; i < arguments.GetSize(); ++i)
        {
            const uint32 argument = arguments[i];
            const uint32 value = firstChild(argument);
            const uint32 type = mModel.NodeTypes[value];
            if (internal::IsHeterogeneousOperand(intrinsic.Family, i) == true)
            {
                if (intrinsic.Family == internal::IntrinsicFamily::Refract)
                {
                    (void)coerce(value, elementScalar, false);
                }
                (void)setType(argument, mModel.NodeTypes[value]);
                continue;
            }
            const bool isSpreadScalar = isSpreadAllowed == true && (type == elementScalar || isUntyped(type) == true);
            if (isSpreadScalar == true)
            {
                (void)coerce(value, elementScalar, false);
            }
            else if (isBitcast == false)
            {
                (void)coerce(value, operand, false);
            }
            (void)setType(argument, mModel.NodeTypes[value]);
        }
        mModel.NodeSymbols[node] = symbol;
        mModel.NodeCallKinds[node] = CallKind::Intrinsic;
        return result;
    }

    /// Components a construction argument contributes, or zero when it cannot contribute.
    [[nodiscard]] uint32 getComponentCount(uint32 type, ScalarKind kind) const noexcept
    {
        const SemanticType& shape = getType(type);
        if (isUntyped(type) == true)
        {
            return 1;
        }
        if (shape.Scalar != kind)
        {
            return 0;
        }
        if (shape.Kind == TypeKind::Scalar)
        {
            return 1;
        }
        return shape.Kind == TypeKind::Vector ? shape.Rows : 0;
    }

    [[nodiscard]] uint32 checkConstruction(uint32 node,
                                           uint32 type,
                                           const Array<uint32>& arguments,
                                           const Array<internal::ArgumentFacts>& facts) noexcept
    {
        if (rejectMarks(node, arguments, "constructions and conversions") == false)
        {
            return TypeTable::ERROR_TYPE;
        }
        for (const internal::ArgumentFacts& fact : facts)
        {
            if (isError(fact.Type) == true)
            {
                return type;
            }
        }
        const SemanticType& shape = getType(type);
        const TypeNameText typeName = nameOf(type);
        const usize count = arguments.GetSize();
        // One value of another element type, enum or shape of the same size: an explicit conversion.
        if (count == 1)
        {
            const uint32 value = firstChild(arguments[0]);
            const SemanticType& from = getType(facts[0].Type);
            const bool isFromBool =
                from.Kind == TypeKind::Scalar || from.Kind == TypeKind::Vector || from.Kind == TypeKind::Matrix
                    ? from.Scalar == ScalarKind::Bool
                    : false;
            const bool isToBool = shape.Kind != TypeKind::Enum && shape.Scalar == ScalarKind::Bool;
            const bool isSameShape =
                (from.Kind == shape.Kind && from.Rows == shape.Rows && from.Columns == shape.Columns) ||
                (shape.Kind == TypeKind::Scalar && from.Kind == TypeKind::Enum) ||
                (shape.Kind == TypeKind::Enum && from.Kind == TypeKind::Scalar) ||
                (shape.Kind == TypeKind::Enum && from.Kind == TypeKind::Enum);
            const bool isIntegerSide = shape.Kind != TypeKind::Enum || internal::IsIntegerScalar(from.Scalar) == true ||
                                       from.Kind == TypeKind::Enum;
            if (isUntyped(facts[0].Type) == true && shape.Kind != TypeKind::Vector && shape.Kind != TypeKind::Matrix)
            {
                const uint32 target = shape.Kind == TypeKind::Enum ? mTypes.GetScalar(shape.Scalar) : type;
                if (coerce(value, target, false) == false)
                {
                    return type;
                }
                mModel.NodeCallKinds[node] = CallKind::Conversion;
                mModel.NodeIntegerConstants[node] = getConstant(value);
                return type;
            }
            if (isSameShape == true && isFromBool == isToBool && isIntegerSide == true)
            {
                mModel.NodeCallKinds[node] = CallKind::Conversion;
                const IntegerConstant constant = getConstant(value);
                if (constant.IsKnown == true && shape.Kind == TypeKind::Scalar &&
                    internal::IsIntegerScalar(shape.Scalar) == true)
                {
                    foldTyped(node, constant.Value, type);
                }
                return type;
            }
            if (isFromBool != isToBool && isSameShape == true)
            {
                report(DiagnosticCode::InvalidConstruction,
                       node,
                       ComposeMessage("bool and numbers do not convert; compare with '!= 0' or select with '?:'"));
                return type;
            }
        }
        if (shape.Kind == TypeKind::Vector)
        {
            uint32 components = 0;
            for (usize i = 0; i < count; ++i)
            {
                const uint32 contribution = getComponentCount(facts[i].Type, shape.Scalar);
                if (contribution == 0)
                {
                    components = 0;
                    break;
                }
                components += contribution;
            }
            const bool isSplat = count == 1 && components == 1;
            if (components == shape.Rows || isSplat == true)
            {
                for (const uint32 argument : arguments)
                {
                    if (isUntyped(mModel.NodeTypes[firstChild(argument)]) == true)
                    {
                        (void)coerce(firstChild(argument), mTypes.GetScalar(shape.Scalar), false);
                    }
                }
                mModel.NodeCallKinds[node] = CallKind::Construction;
                return type;
            }
        }
        if (shape.Kind == TypeKind::Matrix)
        {
            bool isRows = count == shape.Rows;
            bool isScalars = count == static_cast<usize>(shape.Rows) * shape.Columns;
            for (usize i = 0; i < count; ++i)
            {
                const uint32 contribution = getComponentCount(facts[i].Type, shape.Scalar);
                const bool isVectorRow = getType(facts[i].Type).Kind == TypeKind::Vector;
                isRows = isRows == true && isVectorRow == true && contribution == shape.Columns;
                isScalars = isScalars == true && contribution == 1;
            }
            if (isRows == true || isScalars == true)
            {
                for (const uint32 argument : arguments)
                {
                    if (isUntyped(mModel.NodeTypes[firstChild(argument)]) == true)
                    {
                        (void)coerce(firstChild(argument), mTypes.GetScalar(shape.Scalar), false);
                    }
                }
                mModel.NodeCallKinds[node] = CallKind::Construction;
                return type;
            }
        }
        report(DiagnosticCode::InvalidConstruction,
               node,
               ComposeMessage(typeName.GetView(),
                              " cannot be built from these arguments; vectors take components of their element "
                              "type, or one value to convert"));
        return type;
    }

    [[nodiscard]] uint32 resolveCall(uint32 node,
                                     uint32 head,
                                     uint32 object,
                                     const Array<uint32>& arguments,
                                     const Array<internal::ArgumentFacts>& facts) noexcept
    {
        const foundation::BorrowedView<const internal::ArgumentFacts> argumentView(facts.GetData(), facts.GetSize());
        uint32 best = NO_SYMBOL;
        uint32 bestConversions = 0;
        uint32 ties = 0;
        uint32 candidateCount = 0;
        uint32 unfinishedCount = 0;
        bool isConstraintFailure = false;
        Array<uint32> tied;
        Array<internal::BindingResult> tiedBindings;
        internal::BindingResult bestBinding;
        internal::BindingResult lastFailure;
        uint32 unfinished = NO_SYMBOL;
        internal::BindingResult unfinishedBinding;
        foundation::StaticArray<internal::ParameterFacts, MAX_FUNCTION_PARAMETERS> parameters{};
        for (uint32 candidate = head; candidate != NO_SYMBOL; candidate = mNextOverloads[candidate])
        {
            ++candidateCount;
            const Symbol& function = mModel.Symbols[candidate];
            fillParameterFacts(candidate, parameters);
            internal::BindingResult binding;
            const bool isViable = internal::BindArguments(
                argumentView,
                foundation::BorrowedView<const internal::ParameterFacts>(parameters.GetData(), function.MemberCount),
                mModel.Types.AsView(),
                binding);
            if (isViable == false)
            {
                lastFailure = binding;
                // Binding stops at a missing argument only after every written one binds.
                if (binding.Failure == internal::BindingFailure::Missing && isUnfinishedCall(node) == true)
                {
                    ++unfinishedCount;
                    unfinished = candidate;
                    unfinishedBinding = binding;
                }
                continue;
            }
            if (satisfiesConstraints(candidate, binding) == false)
            {
                isConstraintFailure = true;
                continue;
            }
            // Fewer constant adaptations win; at equal adaptations a function beats a template, and
            // among templates the most constrained wins. A label's dropped prefix never competes with a
            // parameter that has the written name.
            const uint32 rank = binding.ConversionCount * 2 + (function.TypeParameterCount > 0 ? 1 : 0) +
                                (binding.HasPrefixedLabel == true ? PREFIXED_LABEL_RANK : 0);
            if (best == NO_SYMBOL || rank < bestConversions)
            {
                best = candidate;
                bestConversions = rank;
                bestBinding = binding;
                ties = 0;
                tied.Clear();
                tiedBindings.Clear();
            }
            else if (rank == bestConversions)
            {
                ++ties;
            }
            if (rank == bestConversions && (tied.TryAdd(candidate) == false || tiedBindings.TryAdd(binding) == false))
            {
                mSink.ReportOutOfMemory();
                mIsFatal = true;
                return TypeTable::ERROR_TYPE;
            }
        }
        if (best == NO_SYMBOL && unfinishedCount == 1 && satisfiesConstraints(unfinished, unfinishedBinding) == true)
        {
            best = unfinished;
            bestBinding = unfinishedBinding;
        }
        const std::string_view name = getSymbolName(head);
        if (best == NO_SYMBOL && unfinishedCount > 1)
        {
            report(DiagnosticCode::AmbiguousCall,
                   node,
                   ComposeMessage("several overloads of '", name, "' accept the arguments written so far"));
            return TypeTable::ERROR_TYPE;
        }
        if (best == NO_SYMBOL && isConstraintFailure == true)
        {
            report(DiagnosticCode::TemplateDeduction,
                   node,
                   ComposeMessage("the arguments of '",
                                  name,
                                  "' do not satisfy its template constraints: each type must conform to the interfaces "
                                  "its parameter names"));
            return TypeTable::ERROR_TYPE;
        }
        if (best == NO_SYMBOL)
        {
            if (candidateCount == 1)
            {
                reportBindingFailure(node, head, arguments, lastFailure);
            }
            else
            {
                reportOverloadFailure(node, head, candidateCount, arguments, facts);
            }
            return TypeTable::ERROR_TYPE;
        }
        if (ties > 0 && mModel.Symbols[best].TypeParameterCount > 0)
        {
            const uint32 winner = pickMostConstrained(tied);
            for (usize i = 0; i < tied.GetSize() && winner != NO_SYMBOL; ++i)
            {
                if (tied[i] == winner)
                {
                    best = winner;
                    bestBinding = tiedBindings[i];
                    ties = 0;
                }
            }
            if (ties > 0)
            {
                report(DiagnosticCode::InvalidConstraint,
                       node,
                       ComposeMessage("several templates '",
                                      name,
                                      "' accept these arguments and neither's constraints subsume the other's"));
                return TypeTable::ERROR_TYPE;
            }
        }
        if (ties > 0)
        {
            report(DiagnosticCode::AmbiguousCall,
                   node,
                   ComposeMessage("several overloads of '",
                                  name,
                                  "' accept these arguments; name the argument types explicitly"));
            return TypeTable::ERROR_TYPE;
        }
        const Symbol& function = mModel.Symbols[best];
        mModel.NodeSymbols[node] = best;
        if (function.IsSpecialized == true)
        {
            (void)requireSpecialization(node, best, bestBinding.TypeArguments);
        }
        if (function.TypeParameterCount > 0)
        {
            mModel.NodeTypeArguments[node] = static_cast<uint32>(mModel.TypeArguments.GetSize());
            for (uint32 i = 0; i < function.TypeParameterCount; ++i)
            {
                if (mModel.TypeArguments.TryAdd(bestBinding.TypeArguments[i]) == false)
                {
                    mSink.ReportOutOfMemory();
                    mIsFatal = true;
                    return TypeTable::ERROR_TYPE;
                }
            }
        }
        mModel.NodeCallKinds[node] = function.Parent != NO_SYMBOL ? CallKind::Method : CallKind::Function;
        if (object != NO_NODE)
        {
            mModel.NodeSymbols[firstChild(node)] = best;
        }
        checkMethodContext(node, function, object);
        Array<WritableArgument> writable;
        for (usize i = 0; i < arguments.GetSize(); ++i)
        {
            const uint32 argument = arguments[i];
            const uint32 value = firstChild(argument);
            const uint32 position = bestBinding.ParameterOfArgument[i];
            const Symbol& parameter = mModel.Symbols[mModel.Members[function.FirstMember + position]];
            mModel.NodeParameters[argument] = position;
            uint32 parameterType = substitute(parameter.Type, best, bestBinding.TypeArguments);
            if (getKind(value) != SyntaxKind::InitializerList &&
                internal::MatchesInferredArrayLength(mModel.Types.AsView(), mModel.NodeTypes[value], parameterType) ==
                    true)
            {
                parameterType = mModel.NodeTypes[value];
            }
            if (getKind(value) == SyntaxKind::InitializerList)
            {
                (void)checkExpression(value, parameterType);
            }
            else
            {
                (void)coerce(value, parameterType, false);
            }
            (void)setType(argument, parameterType);
            const ParameterContract contract{spell(parameter.NameToken), parameter.Direction};
            const bool isLastPositional =
                i + 1 == arguments.GetSize() || getNode(arguments[i + 1]).Binding != ArgumentBinding::Positional;
            checkArgumentDirection(argument, contract, hasWritableParameter(function), isLastPositional, writable);
        }
        checkAliasing(writable);
        return substitute(function.Type, best, bestBinding.TypeArguments);
    }

    /// The position of template parameter type `type` among `function`'s, or NO_TYPE_PARAMETER.
    [[nodiscard]] uint32 findTypeParameterPosition(uint32 function, uint32 type) const noexcept
    {
        const Symbol& declared = mModel.Symbols[function];
        for (uint32 i = 0; i < declared.TypeParameterCount; ++i)
        {
            if (mModel.Symbols[mModel.TypeParameters[declared.FirstTypeParameter + i]].Type == type)
            {
                return i;
            }
        }
        return internal::NO_TYPE_PARAMETER;
    }

    /// True when every template argument of `binding` was deduced and conforms to the interfaces
    /// its parameter's constraints name.
    [[nodiscard]] bool satisfiesConstraints(uint32 function, const internal::BindingResult& binding) noexcept
    {
        const Symbol& declared = mModel.Symbols[function];
        for (uint32 i = 0; i < declared.TypeParameterCount; ++i)
        {
            const uint32 argument = binding.TypeArguments[i];
            if (argument == NO_TYPE)
            {
                return false;
            }
            const uint32 parameterType = mModel.Symbols[mModel.TypeParameters[declared.FirstTypeParameter + i]].Type;
            for (const Conformance& conformance : mModel.Conformances)
            {
                if (conformance.Type == parameterType && isError(argument) == false &&
                    conformsTo(argument, conformance.Interface) == false)
                {
                    return false;
                }
            }
        }
        return declared.TypeParameterCount == 0 || satisfiesConcepts(function, binding.TypeArguments) == true;
    }

    /// True for the call CheckOptions::UnfinishedCall names by the offset of its function name.
    [[nodiscard]] bool isUnfinishedCall(uint32 node) const noexcept
    {
        if (mOptions.UnfinishedCall == NO_UNFINISHED_CALL)
        {
            return false;
        }
        const uint32 callee = mTree.Nodes[firstChild(node)].Token;
        return callee != NO_TOKEN && mInput.Tokens[callee].Location.FileIndex == 0 &&
               mInput.Tokens[callee].ExpansionIndex == NO_EXPANSION &&
               mInput.Tokens[callee].Location.ByteOffset == mOptions.UnfinishedCall;
    }

    void fillParameterFacts(
        uint32 candidate,
        foundation::StaticArray<internal::ParameterFacts, MAX_FUNCTION_PARAMETERS>& outParameters) const noexcept
    {
        const Symbol& function = mModel.Symbols[candidate];
        for (uint32 p = 0; p < function.MemberCount && p < MAX_FUNCTION_PARAMETERS; ++p)
        {
            const uint32 parameter = mModel.Members[function.FirstMember + p];
            const Symbol& declared = mModel.Symbols[parameter];
            outParameters[p].Name = getSymbolName(parameter);
            outParameters[p].Type = declared.Type;
            outParameters[p].HasDefault = declared.HasDefault;
            outParameters[p].CanTakeInitializer =
                getType(declared.Type).Kind == TypeKind::Struct && isOpaque(declared.Type) == false;
            outParameters[p].TypeParameter = findTypeParameterPosition(candidate, declared.Type);
            // A Slang declaration keeps the names of its module, so a label must match them exactly.
            outParameters[p].PrefixDirection =
                function.IsExtern == true ? ParameterDirection::Unmarked : declared.Direction;
            outParameters[p].CanOmitPrefix =
                function.IsExtern == false && mOptions.Arguments == ArgumentRule::Compatible;
            outParameters[p].IsBoolean = declared.Type == mTypes.GetScalar(ScalarKind::Bool);
        }
    }

    [[nodiscard]] bool isArgumentCompatibleWithParameter(const internal::ArgumentFacts& argument,
                                                         const internal::ParameterFacts& parameter) const noexcept
    {
        if (argument.Type == NO_TYPE)
        {
            return parameter.CanTakeInitializer == true;
        }
        if (parameter.TypeParameter != internal::NO_TYPE_PARAMETER && parameter.TypeParameter < MAX_TEMPLATE_PARAMETERS)
        {
            const TypeKind kind = mTypes.Get(argument.Type).Kind;
            return kind != TypeKind::UntypedInteger && kind != TypeKind::UntypedFloat;
        }
        return internal::IsImplicitlyConvertible(mModel.Types.AsView(), argument.Type, parameter.Type) == true;
    }

    [[nodiscard]] std::string_view
    findClosestParameterSuggestion(std::string_view argumentName,
                                   const internal::ArgumentFacts& argument,
                                   uint32 head,
                                   uint32 closestCandidate,
                                   uint32 closestTieCount,
                                   const internal::CandidateFailureSummary& closestSummary) const noexcept
    {
        foundation::StaticArray<internal::ParameterFacts, MAX_FUNCTION_PARAMETERS> parameters{};
        if (closestTieCount == 1 && closestCandidate != NO_SYMBOL && closestSummary.UnknownNameCount == 1 &&
            closestSummary.MissingRequiredCount == 1)
        {
            const Symbol& declared = mModel.Symbols[closestCandidate];
            if (closestSummary.FirstMissingParameter < declared.MemberCount &&
                closestSummary.FirstMissingParameter < MAX_FUNCTION_PARAMETERS)
            {
                fillParameterFacts(closestCandidate, parameters);
                const internal::ParameterFacts& missingParameter = parameters[closestSummary.FirstMissingParameter];
                uint32 spellingDistance = 0;
                if (isArgumentCompatibleWithParameter(argument, missingParameter) == true ||
                    IsCloseParameterSpelling(argumentName, missingParameter.Name, spellingDistance) == true)
                {
                    return missingParameter.Name;
                }
            }
        }
        std::string_view bestName;
        uint32 bestDistance = static_cast<uint32>(MAX_PARAMETER_SUGGESTION_LENGTH + 1);
        bool isBestTypeMatch = false;
        bool isAmbiguous = false;
        const auto considerParameter =
            [&](const internal::ParameterFacts& parameter) noexcept { // ludus-style: inferred-type: lambda closure
                uint32 distance = 0;
                if (IsCloseParameterSpelling(argumentName, parameter.Name, distance) == false)
                {
                    return;
                }
                const bool isTypeMatch = isArgumentCompatibleWithParameter(argument, parameter);
                if (bestName.empty() == true || distance < bestDistance ||
                    (distance == bestDistance && isTypeMatch == true && isBestTypeMatch == false))
                {
                    bestName = parameter.Name;
                    bestDistance = distance;
                    isBestTypeMatch = isTypeMatch;
                    isAmbiguous = false;
                }
                else if (distance == bestDistance && isTypeMatch == isBestTypeMatch && parameter.Name != bestName)
                {
                    isAmbiguous = true;
                }
            };
        if (closestTieCount == 1 && closestCandidate != NO_SYMBOL)
        {
            const Symbol& declared = mModel.Symbols[closestCandidate];
            fillParameterFacts(closestCandidate, parameters);
            for (uint32 p = 0; p < declared.MemberCount && p < MAX_FUNCTION_PARAMETERS; ++p)
            {
                if (closestSummary.IsParameterBound[p] == false)
                {
                    considerParameter(parameters[p]);
                }
            }
        }
        else
        {
            for (uint32 candidate = head; candidate != NO_SYMBOL; candidate = mNextOverloads[candidate])
            {
                const Symbol& declared = mModel.Symbols[candidate];
                fillParameterFacts(candidate, parameters);
                for (uint32 p = 0; p < declared.MemberCount && p < MAX_FUNCTION_PARAMETERS; ++p)
                {
                    considerParameter(parameters[p]);
                }
            }
        }
        return isAmbiguous == false ? bestName : std::string_view{};
    }

    void reportOverloadFailure(uint32 node,
                               uint32 head,
                               uint32 candidateCount,
                               const Array<uint32>& arguments,
                               const Array<internal::ArgumentFacts>& facts) noexcept
    {
        const std::string_view name = getSymbolName(head);
        const foundation::BorrowedView<const internal::ArgumentFacts> argumentView(facts.GetData(), facts.GetSize());
        foundation::StaticArray<internal::ParameterFacts, MAX_FUNCTION_PARAMETERS> parameters{};
        uint32 closestCandidate = NO_SYMBOL;
        internal::CandidateFailureSummary closestSummary{};
        uint32 closestPenalty = UINT32_MAXIMUM;
        uint32 closestMatched = 0;
        uint32 closestTieCount = 0;
        uint32 maxParameterCount = 0;
        uint32 minRequiredCount = UINT32_MAXIMUM;
        for (uint32 candidate = head; candidate != NO_SYMBOL; candidate = mNextOverloads[candidate])
        {
            const Symbol& declared = mModel.Symbols[candidate];
            const uint32 parameterCount =
                declared.MemberCount < MAX_FUNCTION_PARAMETERS ? declared.MemberCount : MAX_FUNCTION_PARAMETERS;
            fillParameterFacts(candidate, parameters);
            if (parameterCount > maxParameterCount)
            {
                maxParameterCount = parameterCount;
            }
            uint32 requiredCount = 0;
            for (uint32 p = 0; p < parameterCount; ++p)
            {
                if (parameters[p].HasDefault == false)
                {
                    ++requiredCount;
                }
            }
            if (requiredCount < minRequiredCount)
            {
                minRequiredCount = requiredCount;
            }
            internal::CandidateFailureSummary summary{};
            internal::EvaluateCandidateFailure(
                argumentView,
                foundation::BorrowedView<const internal::ParameterFacts>(parameters.GetData(), parameterCount),
                mModel.Types.AsView(),
                summary);
            const uint32 penalty = ComputeCandidatePenalty(summary);
            if (closestCandidate == NO_SYMBOL || penalty < closestPenalty ||
                (penalty == closestPenalty && summary.MatchedArguments > closestMatched))
            {
                closestCandidate = candidate;
                closestSummary = summary;
                closestPenalty = penalty;
                closestMatched = summary.MatchedArguments;
                closestTieCount = 1;
            }
            else if (penalty == closestPenalty && summary.MatchedArguments == closestMatched)
            {
                ++closestTieCount;
            }
        }

        // First check if any named argument does not exist on any overload at all.
        for (usize i = 0; i < facts.GetSize(); ++i)
        {
            if (facts[i].Name.empty() == true)
            {
                continue;
            }
            bool isKnownInAnyOverload = false;
            for (uint32 candidate = head; candidate != NO_SYMBOL; candidate = mNextOverloads[candidate])
            {
                const Symbol& declared = mModel.Symbols[candidate];
                fillParameterFacts(candidate, parameters);
                for (uint32 p = 0; p < declared.MemberCount && p < MAX_FUNCTION_PARAMETERS; ++p)
                {
                    if (parameters[p].Name == facts[i].Name ||
                        internal::IsPrefixedNameOf(facts[i].Name,
                                                   parameters[p].Name,
                                                   parameters[p].PrefixDirection,
                                                   parameters[p].IsBoolean) == true)
                    {
                        isKnownInAnyOverload = true;
                        break;
                    }
                }
                if (isKnownInAnyOverload == true)
                {
                    break;
                }
            }
            if (isKnownInAnyOverload == false)
            {
                const uint32 argumentNode = i < arguments.GetSize() ? arguments[i] : node;
                const std::string_view suggestion = findClosestParameterSuggestion(facts[i].Name,
                                                                                   facts[i],
                                                                                   head,
                                                                                   closestCandidate,
                                                                                   closestTieCount,
                                                                                   closestSummary);
                if (suggestion.empty() == false)
                {
                    report(DiagnosticCode::NoMatchingOverload,
                           argumentNode,
                           ComposeMessage("none of the ",
                                          uint64{candidateCount},
                                          " overloads of '",
                                          name,
                                          "' have a parameter '",
                                          facts[i].Name,
                                          "'; did you mean '",
                                          suggestion,
                                          "'?"));
                }
                else
                {
                    report(DiagnosticCode::NoMatchingOverload,
                           argumentNode,
                           ComposeMessage("none of the ",
                                          uint64{candidateCount},
                                          " overloads of '",
                                          name,
                                          "' have a parameter '",
                                          facts[i].Name,
                                          "'"));
                }
                return;
            }
        }

        // When one overload is uniquely closest, surface its specific binding failure.
        if (closestTieCount == 1 && closestCandidate != NO_SYMBOL)
        {
            const Symbol& declared = mModel.Symbols[closestCandidate];
            if (closestSummary.UnknownNameCount > 0 && closestSummary.DuplicateCount == 0 &&
                closestSummary.TooManyCount == 0 && closestSummary.TypeMismatchCount == 0 &&
                closestSummary.FirstUnknownArgument < facts.GetSize())
            {
                const uint32 argumentIndex = closestSummary.FirstUnknownArgument;
                const uint32 argumentNode = argumentIndex < arguments.GetSize() ? arguments[argumentIndex] : node;
                const std::string_view suggestion = findClosestParameterSuggestion(facts[argumentIndex].Name,
                                                                                   facts[argumentIndex],
                                                                                   head,
                                                                                   closestCandidate,
                                                                                   closestTieCount,
                                                                                   closestSummary);
                if (suggestion.empty() == false)
                {
                    report(DiagnosticCode::NoMatchingOverload,
                           argumentNode,
                           ComposeMessage("none of the ",
                                          uint64{candidateCount},
                                          " overloads of '",
                                          name,
                                          "' accept these arguments; closest overload has no parameter '",
                                          facts[argumentIndex].Name,
                                          "' (did you mean '",
                                          suggestion,
                                          "'?)"));
                }
                else
                {
                    report(DiagnosticCode::NoMatchingOverload,
                           argumentNode,
                           ComposeMessage("none of the ",
                                          uint64{candidateCount},
                                          " overloads of '",
                                          name,
                                          "' accept these arguments; closest overload has no parameter '",
                                          facts[argumentIndex].Name,
                                          "'"));
                }
                return;
            }
            if (closestSummary.DuplicateCount > 0 && closestSummary.UnknownNameCount == 0 &&
                closestSummary.TooManyCount == 0 && closestSummary.FirstDuplicateParameter < declared.MemberCount)
            {
                const uint32 argumentIndex = closestSummary.FirstDuplicateArgument;
                const uint32 argumentNode = argumentIndex < arguments.GetSize() ? arguments[argumentIndex] : node;
                const std::string_view parameterName =
                    getSymbolName(mModel.Members[declared.FirstMember + closestSummary.FirstDuplicateParameter]);
                report(DiagnosticCode::NoMatchingOverload,
                       argumentNode,
                       ComposeMessage("none of the ",
                                      uint64{candidateCount},
                                      " overloads of '",
                                      name,
                                      "' accept these arguments; parameter '",
                                      parameterName,
                                      "' is bound more than once"));
                return;
            }
            if (closestSummary.TypeMismatchCount > 0 && closestSummary.UnknownNameCount == 0 &&
                closestSummary.DuplicateCount == 0 && closestSummary.TooManyCount == 0 &&
                closestSummary.MissingRequiredCount == 0 &&
                closestSummary.FirstTypeMismatchArgument < facts.GetSize() &&
                closestSummary.FirstTypeMismatchParameter < declared.MemberCount)
            {
                const uint32 argumentIndex = closestSummary.FirstTypeMismatchArgument;
                const uint32 argumentNode = argumentIndex < arguments.GetSize() ? arguments[argumentIndex] : node;
                const uint32 parameterSymbol =
                    mModel.Members[declared.FirstMember + closestSummary.FirstTypeMismatchParameter];
                const std::string_view parameterName = getSymbolName(parameterSymbol);
                const uint32 argumentType = facts[argumentIndex].Type;
                if (argumentType == NO_TYPE)
                {
                    report(DiagnosticCode::NoMatchingOverload,
                           argumentNode,
                           ComposeMessage("none of the ",
                                          uint64{candidateCount},
                                          " overloads of '",
                                          name,
                                          "' accept these arguments; closest overload parameter '",
                                          parameterName,
                                          "' cannot take a designated initializer"));
                }
                else
                {
                    const TypeNameText expectedName = nameOf(mModel.Symbols[parameterSymbol].Type);
                    const TypeNameText foundName = nameOf(argumentType);
                    report(DiagnosticCode::NoMatchingOverload,
                           argumentNode,
                           ComposeMessage("none of the ",
                                          uint64{candidateCount},
                                          " overloads of '",
                                          name,
                                          "' accept these arguments; closest overload expects ",
                                          expectedName.GetView(),
                                          " for parameter '",
                                          parameterName,
                                          "', found ",
                                          foundName.GetView()));
                }
                return;
            }
            if (closestSummary.MissingRequiredCount > 0 && closestSummary.UnknownNameCount == 0 &&
                closestSummary.DuplicateCount == 0 && closestSummary.TooManyCount == 0 &&
                closestSummary.TypeMismatchCount == 0 && closestSummary.FirstMissingParameter < declared.MemberCount)
            {
                const std::string_view parameterName =
                    getSymbolName(mModel.Members[declared.FirstMember + closestSummary.FirstMissingParameter]);
                if (closestSummary.MissingRequiredCount == 1)
                {
                    report(DiagnosticCode::NoMatchingOverload,
                           node,
                           ComposeMessage("none of the ",
                                          uint64{candidateCount},
                                          " overloads of '",
                                          name,
                                          "' accept these arguments; closest overload is missing required parameter '",
                                          parameterName,
                                          "'"));
                }
                else
                {
                    report(DiagnosticCode::NoMatchingOverload,
                           node,
                           ComposeMessage("none of the ",
                                          uint64{candidateCount},
                                          " overloads of '",
                                          name,
                                          "' accept these arguments; closest overload is missing ",
                                          uint64{closestSummary.MissingRequiredCount},
                                          " required parameters (including '",
                                          parameterName,
                                          "')"));
                }
                return;
            }
            if (closestSummary.TooManyCount > 0 && closestSummary.UnknownNameCount == 0 &&
                closestSummary.DuplicateCount == 0 && closestSummary.TypeMismatchCount == 0 &&
                closestSummary.MissingRequiredCount == 0)
            {
                const uint32 argumentIndex = closestSummary.FirstTooManyArgument;
                const uint32 argumentNode = argumentIndex < arguments.GetSize() ? arguments[argumentIndex] : node;
                report(DiagnosticCode::NoMatchingOverload,
                       argumentNode,
                       ComposeMessage("none of the ",
                                      uint64{candidateCount},
                                      " overloads of '",
                                      name,
                                      "' accept these arguments; closest overload takes ",
                                      uint64{declared.MemberCount},
                                      " arguments, got ",
                                      uint64{arguments.GetSize()}));
                return;
            }
        }

        if (arguments.GetSize() > maxParameterCount)
        {
            report(DiagnosticCode::NoMatchingOverload,
                   node,
                   ComposeMessage("none of the ",
                                  uint64{candidateCount},
                                  " overloads of '",
                                  name,
                                  "' accept ",
                                  uint64{arguments.GetSize()},
                                  " arguments (at most ",
                                  uint64{maxParameterCount},
                                  " expected)"));
            return;
        }
        if (arguments.GetSize() < minRequiredCount)
        {
            report(DiagnosticCode::NoMatchingOverload,
                   node,
                   ComposeMessage("none of the ",
                                  uint64{candidateCount},
                                  " overloads of '",
                                  name,
                                  "' accept ",
                                  uint64{arguments.GetSize()},
                                  " arguments (at least ",
                                  uint64{minRequiredCount},
                                  " required)"));
            return;
        }
        report(DiagnosticCode::NoMatchingOverload,
               node,
               ComposeMessage("none of the ",
                              uint64{candidateCount},
                              " overloads of '",
                              name,
                              "' accept these arguments"));
    }

    void reportBindingFailure(uint32 node,
                              uint32 function,
                              const Array<uint32>& arguments,
                              const internal::BindingResult& failure) noexcept
    {
        const std::string_view name = getSymbolName(function);
        const Symbol& declared = mModel.Symbols[function];
        const uint32 argument =
            failure.FailingArgument < arguments.GetSize() ? arguments[failure.FailingArgument] : node;
        switch (failure.Failure)
        {
            case internal::BindingFailure::TooManyArguments:
                report(DiagnosticCode::NoMatchingOverload,
                       argument,
                       ComposeMessage("'", name, "' takes ", uint64{declared.MemberCount}, " arguments"));
                return;
            case internal::BindingFailure::UnknownName:
                reportArgument(DiagnosticCode::UnknownNamedArgument,
                               argument,
                               ComposeMessage("'", name, "' has no parameter '", spell(getNode(argument).Token), "'"));
                return;
            case internal::BindingFailure::Duplicate:
                reportArgument(DiagnosticCode::DuplicateArgument,
                               argument,
                               ComposeMessage("this argument binds parameter '",
                                              spell(getNode(argument).Token),
                                              "' of '",
                                              name,
                                              "', which is already bound; remove one of them"));
                return;
            case internal::BindingFailure::Missing: {
                const uint32 parameter = mModel.Members[declared.FirstMember + failure.FailingParameter];
                const Symbol& missing = mModel.Symbols[parameter];
                const std::string_view parameterName = getSymbolName(parameter);
                report(DiagnosticCode::MissingArgument,
                       node,
                       missing.HasEntryValue == true ? ComposeMessage("'",
                                                                      name,
                                                                      "' needs a destination for parameter '",
                                                                      parameterName,
                                                                      "' (initialized on entry, still required); add '",
                                                                      parameterName,
                                                                      " ",
                                                                      spellBinding(missing.Direction),
                                                                      " value'")
                                                     : ComposeMessage("'",
                                                                      name,
                                                                      "' needs a value for parameter '",
                                                                      parameterName,
                                                                      "'; add '",
                                                                      parameterName,
                                                                      " ",
                                                                      spellBinding(missing.Direction),
                                                                      " value'"));
                return;
            }
            case internal::BindingFailure::TypeMismatch: {
                const Symbol& parameter =
                    mModel.Symbols[mModel.Members[declared.FirstMember + failure.FailingParameter]];
                const uint32 value = firstChild(argument);
                if (getKind(value) == SyntaxKind::InitializerList)
                {
                    report(DiagnosticCode::InvalidInitializer,
                           value,
                           ComposeMessage("this parameter is not a struct a designated initializer can build"));
                    return;
                }
                (void)coerce(value, parameter.Type, false);
                return;
            }
            case internal::BindingFailure::None:
                return;
        }
    }

    void checkMethodContext(uint32 node, const Symbol& function, uint32 object) noexcept
    {
        if (function.Parent == NO_SYMBOL || function.IsMutating == false)
        {
            return;
        }
        if (object != NO_NODE)
        {
            (void)requireAssignable(object);
        }
        else if (mFunction.IsMutating == false)
        {
            report(DiagnosticCode::NotAssignable,
                   node,
                   ComposeMessage("a method that is not [mutating] cannot call the mutating method '",
                                  spell(function.NameToken),
                                  "'"));
        }
    }

    /// What a call argument must state: the parameter's name and direction. Built-in functions have no
    /// parameter symbols.
    struct ParameterContract final
    {
        std::string_view Name;
        ParameterDirection Direction = ParameterDirection::Unmarked;

        [[nodiscard]] LUDUS_INLINE bool IsWritable() const noexcept
        {
            return Direction == ParameterDirection::Out || Direction == ParameterDirection::Inout;
        }
    };

    /// The operator that binds a named argument to a parameter of `direction`.
    [[nodiscard]] static std::string_view spellBinding(ParameterDirection direction) noexcept
    {
        return direction == ParameterDirection::Out ? "=>" : direction == ParameterDirection::Inout ? "<=>" : "=";
    }

    [[nodiscard]] static std::string_view spellDirection(ParameterDirection direction) noexcept
    {
        return direction == ParameterDirection::Out ? "out" : direction == ParameterDirection::Inout ? "inout" : "in";
    }

    /// True when `function` has an `out` or `inout` parameter, whether or not a call supplies it.
    [[nodiscard]] bool hasWritableParameter(const Symbol& function) const noexcept
    {
        for (uint32 i = 0; i < function.MemberCount; ++i)
        {
            const ParameterDirection direction = mModel.Symbols[mModel.Members[function.FirstMember + i]].Direction;
            if (direction == ParameterDirection::Out || direction == ParameterDirection::Inout)
            {
                return true;
            }
        }
        return false;
    }

    /// The token of the `out` or `inout` mark of `argument`, or NO_TOKEN. `=>` and `<=>` are not marks.
    [[nodiscard]] uint32 findMark(uint32 argument) const noexcept
    {
        const SyntaxNode& syntax = getNode(argument);
        const bool isMarkable =
            syntax.Binding == ArgumentBinding::Positional || syntax.Binding == ArgumentBinding::Equal;
        const uint32 valueToken = getNode(syntax.FirstChild).FirstToken;
        return isMarkable == true && syntax.Direction != ParameterDirection::Unmarked && valueToken != 0
                   ? valueToken - 1
                   : NO_TOKEN;
    }

    /// The fix that writes `argument` as `name = value`, `name => value` or `name <=> value`, with the
    /// parameter's current name.
    [[nodiscard]] DiagnosticFix makeBindingFix(uint32 argument, const ParameterContract& contract) const noexcept
    {
        const SyntaxNode& syntax = getNode(argument);
        const uint32 mark = findMark(argument);
        internal::FixBuilder fix(mRequest, mInput);
        if (syntax.Binding != ArgumentBinding::Positional)
        {
            if (spell(syntax.Token) != contract.Name)
            {
                fix.Replace(syntax.Token, contract.Name);
            }
            // The operator follows the label.
            fix.Replace(syntax.Token + 1, spellBinding(contract.Direction));
            if (mark != NO_TOKEN)
            {
                fix.Remove(mark);
            }
            return fix.GetFix();
        }
        FixText label;
        if (label.TryAssign(contract.Name) != foundation::StringStatus::Ok ||
            label.TryAppend(" ") != foundation::StringStatus::Ok ||
            label.TryAppend(spellBinding(contract.Direction)) != foundation::StringStatus::Ok)
        {
            return DiagnosticFix{};
        }
        if (mark != NO_TOKEN)
        {
            fix.Replace(mark, label.GetView());
            return fix.GetFix();
        }
        if (label.TryAppend(" ") != foundation::StringStatus::Ok)
        {
            return DiagnosticFix{};
        }
        fix.InsertBefore(getNode(syntax.FirstChild).FirstToken, label.GetView());
        return fix.GetFix();
    }

    /// The fix that marks a compatible argument `out` or `inout`, or removes its mark.
    [[nodiscard]] DiagnosticFix makeMarkFix(uint32 argument, const ParameterContract& contract) const noexcept
    {
        const uint32 mark = findMark(argument);
        internal::FixBuilder fix(mRequest, mInput);
        if (contract.IsWritable() == false)
        {
            fix.Remove(mark);
        }
        else if (mark != NO_TOKEN)
        {
            fix.Replace(mark, spellDirection(contract.Direction));
        }
        else
        {
            fix.InsertBefore(getNode(getNode(argument).FirstChild).FirstToken,
                             contract.Direction == ParameterDirection::Out ? "out " : "inout ");
        }
        return fix.GetFix();
    }

    /// Report that `argument` states another direction than its parameter.
    void reportDirection(uint32 argument, const ParameterContract& contract) noexcept
    {
        const SyntaxNode& syntax = getNode(argument);
        const bool isOperator = syntax.Binding == ArgumentBinding::Output || syntax.Binding == ArgumentBinding::Update;
        const bool isNamed = syntax.Binding != ArgumentBinding::Positional;
        const std::string_view direction = spellDirection(contract.Direction);
        if (isOperator == true || (isNamed == true && mOptions.Arguments == ArgumentRule::Directional))
        {
            const std::string_view operation = spellBinding(contract.Direction);
            reportArgument(DiagnosticCode::DirectionMismatch,
                           argument,
                           ComposeMessage("parameter '",
                                          contract.Name,
                                          "' is ",
                                          contract.IsWritable() == true ? direction : std::string_view("an input"),
                                          "; write '",
                                          contract.Name,
                                          " ",
                                          operation,
                                          " value'"),
                           makeBindingFix(argument, contract));
            return;
        }
        if (contract.IsWritable() == false)
        {
            reportArgument(DiagnosticCode::DirectionMismatch,
                           argument,
                           ComposeMessage("parameter '", contract.Name, "' is an input; remove the mark"),
                           makeMarkFix(argument, contract));
            return;
        }
        reportArgument(DiagnosticCode::DirectionMismatch,
                       argument,
                       ComposeMessage("parameter '",
                                      contract.Name,
                                      "' is ",
                                      direction,
                                      "; mark the argument '",
                                      direction,
                                      " value'"),
                       makeMarkFix(argument, contract));
    }

    /// @brief Check how `argument` is written against its parameter, after the signature is selected.
    ///
    /// ArgumentRule::Directional adds that a call with a writable parameter names every argument and
    /// states the direction with the operator alone.
    /// @param isEveryArgumentNamed True when the selected signature has a writable parameter.
    /// @param isLastPositional True when naming this argument leaves no positional one after it, so
    /// its fix is offered: applied from the last argument to the first, each step still parses.
    /// @return False after a diagnostic that leaves the argument's direction wrong.
    [[nodiscard]] bool checkArgumentForm(uint32 argument,
                                         const ParameterContract& contract,
                                         bool isEveryArgumentNamed,
                                         bool isLastPositional) noexcept
    {
        const SyntaxNode& syntax = getNode(argument);
        const bool isDirectional = mOptions.Arguments == ArgumentRule::Directional && isEveryArgumentNamed == true;
        const ParameterDirection expected =
            contract.IsWritable() == true ? contract.Direction : ParameterDirection::Unmarked;
        const bool isMatching = syntax.Direction == expected;
        if (isDirectional == true && syntax.Binding == ArgumentBinding::Positional)
        {
            reportArgument(DiagnosticCode::UnnamedArgument,
                           argument,
                           ComposeMessage("a call with an out or inout parameter names every argument; write '",
                                          contract.Name,
                                          " ",
                                          spellBinding(contract.Direction),
                                          " value'"),
                           isLastPositional == true ? makeBindingFix(argument, contract) : DiagnosticFix{});
            return isMatching;
        }
        if (isMatching == false)
        {
            reportDirection(argument, contract);
            return false;
        }
        if (isDirectional == true && spell(syntax.Token) != contract.Name)
        {
            reportArgument(DiagnosticCode::LegacyArgumentName,
                           argument,
                           ComposeMessage("this parameter is now named '",
                                          contract.Name,
                                          "'; write '",
                                          contract.Name,
                                          " ",
                                          spellBinding(contract.Direction),
                                          " value'"),
                           makeBindingFix(argument, contract));
            return true;
        }
        if (isDirectional == true && findMark(argument) != NO_TOKEN)
        {
            reportArgument(DiagnosticCode::LegacyArgumentMark,
                           argument,
                           ComposeMessage("the operator states the direction; write '",
                                          contract.Name,
                                          " ",
                                          spellBinding(contract.Direction),
                                          " value' without '",
                                          spellDirection(contract.Direction),
                                          "'"),
                           makeBindingFix(argument, contract));
        }
        return true;
    }

    /// Check the form of `argument` and, for a writable parameter, that it names assignable storage.
    void checkArgumentDirection(uint32 argument,
                                const ParameterContract& contract,
                                bool isEveryArgumentNamed,
                                bool isLastPositional,
                                Array<WritableArgument>& inoutWritable) noexcept
    {
        if (checkArgumentForm(argument, contract, isEveryArgumentNamed, isLastPositional) == false ||
            contract.IsWritable() == false)
        {
            return;
        }
        const uint32 value = firstChild(argument);
        if (requireAssignable(value) == false)
        {
            return;
        }
        WritableArgument entry;
        entry.Node = value;
        collectAccessPath(value, entry.Path);
        if (inoutWritable.TryAdd(entry) == false)
        {
            mSink.ReportOutOfMemory();
            mIsFatal = true;
        }
    }

    void checkAliasing(const Array<WritableArgument>& writable) noexcept
    {
        for (usize i = 0; i < writable.GetSize(); ++i)
        {
            for (usize j = 0; j < i; ++j)
            {
                if (internal::MayOverlap(writable[i].Path, writable[j].Path) == true)
                {
                    report(DiagnosticCode::AliasedArguments,
                           writable[i].Node,
                           ComposeMessage("this writable argument may share storage with an earlier one; pass "
                                          "separate variables"));
                    break;
                }
            }
        }
    }

    // ----- Lvalues and constants -----------------------------------------------------------------

    /// Report and return false unless `node` names assignable storage.
    [[nodiscard]] bool requireAssignable(uint32 node) noexcept
    {
        if (node == NO_NODE || isError(mModel.NodeTypes[node]) == true)
        {
            return false;
        }
        switch (getKind(node))
        {
            case SyntaxKind::ParenthesizedExpression:
                return requireAssignable(firstChild(node));
            case SyntaxKind::Name: {
                const uint32 symbol = mModel.NodeSymbols[node];
                if (symbol == NO_SYMBOL)
                {
                    return false;
                }
                const Symbol& declared = mModel.Symbols[symbol];
                if (isResource(declared.Type) == true || isBindingArray(declared.Type) == true)
                {
                    report(DiagnosticCode::NotAssignable,
                           node,
                           ComposeMessage("'",
                                          spellNode(node),
                                          "' is a resource binding and cannot be assigned; write the elements of an "
                                          "RWStructuredBuffer or RWTexture2D"));
                    return false;
                }
                // A variable of an extern slang block is a uniform the including Slang code declares,
                // such as a render-graph binding: read-only like a ConstantBuffer.
                if (declared.Kind == SymbolKind::Variable && declared.IsExtern == true &&
                    declared.IsGroupshared == false && declared.IsConstant == false)
                {
                    report(DiagnosticCode::NotAssignable,
                           node,
                           ComposeMessage("'",
                                          spellNode(node),
                                          "' is a uniform declared by Slang and is read-only; copy it into a local "
                                          "variable to change the value"));
                    return false;
                }
                // A const parameter is read-only in the body, like a const local
                // (docs/architecture/shading-language.md#const-parameters).
                if (declared.Kind == SymbolKind::Parameter && declared.IsConstParameter == true)
                {
                    const TypeNameText type = nameOf(declared.Type);
                    report(DiagnosticCode::NotAssignable,
                           node,
                           ComposeMessage("'",
                                          spellNode(node),
                                          "' is the read-only parameter 'const ",
                                          type.GetView(),
                                          " ",
                                          spellNode(node),
                                          "'; copy it into a local variable to change the value, or remove 'const' "
                                          "from the parameter"));
                    return false;
                }
                if (declared.Kind == SymbolKind::Parameter ||
                    (declared.Kind == SymbolKind::Variable && declared.IsConstant == false))
                {
                    return true;
                }
                if (declared.Kind == SymbolKind::Field)
                {
                    if (mFunction.IsMutating == true)
                    {
                        return true;
                    }
                    report(
                        DiagnosticCode::NotAssignable,
                        node,
                        ComposeMessage("'", spellNode(node), "' is a field; mark the method [mutating] to assign it"));
                    return false;
                }
                report(DiagnosticCode::NotAssignable,
                       node,
                       ComposeMessage("'", spellNode(node), "' is a constant and cannot be assigned"));
                return false;
            }
            case SyntaxKind::MemberExpression: {
                if (isResource(mModel.NodeTypes[node]) == true)
                {
                    report(DiagnosticCode::NotAssignable,
                           node,
                           ComposeMessage("The declaring Slang code binds this resource field. Write elements "
                                          "through an RWStructuredBuffer"));
                    return false;
                }
                if (mModel.NodeSymbols[node] == NO_SYMBOL)
                {
                    bool hasRepeat = false;
                    (void)GetSwizzleMask(spellNode(node), MAX_SWIZZLE_COMPONENTS, hasRepeat);
                    if (hasRepeat == true)
                    {
                        report(DiagnosticCode::NotAssignable,
                               node,
                               ComposeMessage("a swizzle that repeats a component cannot be assigned"));
                        return false;
                    }
                }
                const uint32 base = firstChild(node);
                if (isResource(mModel.NodeTypes[base]) == true)
                {
                    report(DiagnosticCode::NotAssignable,
                           node,
                           ComposeMessage("ConstantBuffer values are uniforms and read-only; copy them into a local "
                                          "variable to change them"));
                    return false;
                }
                return requireAssignable(base);
            }
            case SyntaxKind::IndexExpression: {
                const uint32 base = firstChild(node);
                const uint32 baseType = mModel.NodeTypes[base];
                if (isResource(baseType) == true)
                {
                    if (internal::IsWritableResource(getType(baseType).Resource) == true)
                    {
                        return true;
                    }
                    const TypeNameText found = nameOf(baseType);
                    report(DiagnosticCode::NotAssignable,
                           node,
                           ComposeMessage(found.GetView(),
                                          " is read-only; declare it as RWStructuredBuffer to write its elements"));
                    return false;
                }
                return requireAssignable(base);
            }
            default:
                report(DiagnosticCode::NotAssignable,
                       node,
                       ComposeMessage("only variables, fields and elements can be assigned"));
                return false;
        }
    }

    void collectAccessPath(uint32 node, internal::AccessPath& outPath) noexcept
    {
        const SyntaxKind kind = getKind(node);
        if (kind == SyntaxKind::ParenthesizedExpression)
        {
            collectAccessPath(firstChild(node), outPath);
            return;
        }
        if (kind == SyntaxKind::Name)
        {
            outPath = internal::AccessPath{};
            outPath.Root = mModel.NodeSymbols[node];
            return;
        }
        collectAccessPath(firstChild(node), outPath);
        if (outPath.StepCount >= internal::MAX_ACCESS_STEPS)
        {
            return;
        }
        internal::AccessStep step;
        if (kind == SyntaxKind::MemberExpression)
        {
            const uint32 field = mModel.NodeSymbols[node];
            if (field != NO_SYMBOL)
            {
                step.Kind = internal::AccessStepKind::Field;
                step.Value = field;
            }
            else
            {
                bool hasRepeat = false;
                step.Kind = internal::AccessStepKind::Swizzle;
                step.Value = GetSwizzleMask(spellNode(node), MAX_SWIZZLE_COMPONENTS, hasRepeat);
            }
        }
        else
        {
            const uint32 index = nextSibling(firstChild(node));
            const IntegerConstant value = getConstant(index);
            step.Kind = value.IsKnown == true ? internal::AccessStepKind::ConstantIndex
                                              : internal::AccessStepKind::DynamicIndex;
            step.Value = value.IsKnown == true ? static_cast<uint32>(value.Value) : 0;
        }
        outPath.Steps[outPath.StepCount] = step;
        ++outPath.StepCount;
    }

    /// True when `node` is built only from literals, constants and constructions of constants.
    [[nodiscard]] bool isConstantExpression(uint32 node) const noexcept
    {
        if (node == NO_NODE)
        {
            return true;
        }
        switch (getKind(node))
        {
            case SyntaxKind::NumberLiteral:
            case SyntaxKind::BooleanLiteral:
            case SyntaxKind::ScopeExpression:
                return true;
            case SyntaxKind::Name: {
                const uint32 symbol = mModel.NodeSymbols[node];
                return symbol != NO_SYMBOL && mModel.Symbols[symbol].Kind == SymbolKind::Variable &&
                       mModel.Symbols[symbol].IsConstant == true && mModel.Symbols[symbol].IsRuntimeConstant == false;
            }
            case SyntaxKind::CallExpression: {
                if (mModel.NodeCallKinds[node] == CallKind::Function || mModel.NodeCallKinds[node] == CallKind::Method)
                {
                    return false;
                }
                for (uint32 argument = nextSibling(firstChild(node)); argument != NO_NODE;
                     argument = nextSibling(argument))
                {
                    if (isConstantExpression(firstChild(argument)) == false)
                    {
                        return false;
                    }
                }
                return true;
            }
            case SyntaxKind::ParenthesizedExpression:
            case SyntaxKind::UnaryExpression:
            case SyntaxKind::BinaryExpression:
            case SyntaxKind::ConditionalExpression:
            case SyntaxKind::MemberExpression:
            case SyntaxKind::IndexExpression:
            case SyntaxKind::InitializerList:
            case SyntaxKind::FieldInitializer: {
                for (uint32 child = firstChild(node); child != NO_NODE; child = nextSibling(child))
                {
                    if (isConstantExpression(child) == false)
                    {
                        return false;
                    }
                }
                return true;
            }
            default:
                return false;
        }
    }

    const PreprocessRequest& mRequest;
    const PreprocessResult& mInput;
    const SyntaxTree& mTree;
    CheckOptions mOptions;
    SemanticModel& mModel;
    uint32 mNextBindingSlot = 0;
    internal::DiagnosticSink mSink;
    TypeTable mTypes;
    ScopeTable mScopes;
    Array<uint32> mNextOverloads;
    FunctionContext mFunction;
    uint32 mIntrinsicCount = 0;
    uint32 mIncompleteStruct = NO_SYMBOL;
    /// Type parameters of the template being checked, which type and scope names see first.
    Array<uint32> mTemplateParameters;
    /// Every extension so far, in declaration order.
    Array<uint32> mExtensions;
    Array<TemplateRecord> mTemplates;
    /// The role of each struct that a vertex or fragment entry point uses.
    Array<StructRoleRecord> mStructRoles;
    Array<Binding> mBindings;
    /// Names of templates that are specialized; see Symbol::IsSpecialized.
    Array<std::string_view> mSpecializedNames;
    /// True while a specialization is checked.
    bool mIsSpecializing = false;
    /// The next Members slot that checkStruct reserved for a method of the struct being checked.
    uint32 mNextMethodSlot = 0;
    bool mIsInExtern = false;
    bool mIsFatal = false;
};
// NOLINTEND(bugprone-easily-swappable-parameters)
} // namespace

Status Check(const PreprocessRequest& request,
             const PreprocessResult& preprocessed,
             const SyntaxTree& tree,
             const CheckOptions& options,
             SemanticModel& outModel) noexcept
{
    outModel = SemanticModel{};
    Checker checker(request, preprocessed, tree, options, outModel);
    return checker.Run();
}

Status Check(const PreprocessRequest& request,
             const PreprocessResult& preprocessed,
             const SyntaxTree& tree,
             SemanticModel& outModel) noexcept
{
    return Check(request, preprocessed, tree, CheckOptions{}, outModel);
}

TypeNameText FormatTypeName(const SemanticModel& model,
                            uint32 type,
                            const PreprocessRequest& request,
                            const PreprocessResult& preprocessed) noexcept
{
    TypeNameText text;
    const auto append = [&text](std::string_view part) noexcept { // ludus-style: inferred-type: lambda closure
        const usize available = TypeNameText::GetCapacity() - text.GetSize();
        (void)text.TryAppend(part.substr(0, part.size() < available ? part.size() : available));
    };
    const auto appendNumber = [&append](uint32 value) noexcept { // ludus-style: inferred-type: lambda closure
        constexpr usize MAX_DIGITS = 10;
        constexpr uint32 DECIMAL_BASE = 10;
        foundation::StaticArray<char, MAX_DIGITS> digits{};
        usize count = 0;
        do
        {
            digits[MAX_DIGITS - 1 - count] = static_cast<char>('0' + value % DECIMAL_BASE);
            value /= DECIMAL_BASE;
            ++count;
        } while (value != 0);
        append(std::string_view(digits.GetData() + (MAX_DIGITS - count), count));
    };
    if (type >= model.Types.GetSize())
    {
        append("<error>");
        return text;
    }
    foundation::StaticArray<uint32, MAX_SYNTAX_DEPTH> dimensions{};
    usize dimensionCount = 0;
    while (model.Types[type].Kind == TypeKind::Array && model.Types[type].Element < model.Types.GetSize())
    {
        if (dimensionCount < dimensions.GetSize())
        {
            dimensions[dimensionCount] = model.Types[type].Count;
            ++dimensionCount;
        }
        type = model.Types[type].Element;
    }
    const SemanticType& shape = model.Types[type];
    switch (shape.Kind)
    {
        case TypeKind::Error:
            append("<error>");
            break;
        case TypeKind::Void:
            append("void");
            break;
        case TypeKind::UntypedInteger:
            append("an integer constant");
            break;
        case TypeKind::UntypedFloat:
            append("a floating constant");
            break;
        case TypeKind::Scalar:
            append(internal::GetScalarName(shape.Scalar));
            break;
        case TypeKind::Vector:
            append(internal::GetScalarName(shape.Scalar));
            append("x");
            appendNumber(shape.Rows);
            break;
        case TypeKind::Matrix:
            append(internal::GetScalarName(shape.Scalar));
            append("x");
            appendNumber(shape.Rows);
            append("x");
            appendNumber(shape.Columns);
            break;
        case TypeKind::Resource:
            append(internal::GetResourceName(shape.Resource));
            if (shape.Element != NO_TYPE)
            {
                const TypeNameText element = FormatTypeName(model, shape.Element, request, preprocessed);
                append("<");
                append(element.GetView());
                append(">");
            }
            break;
        case TypeKind::Struct:
        case TypeKind::Enum:
        case TypeKind::Interface:
        case TypeKind::TypeParameter:
        case TypeKind::Array:
            if (shape.Symbol < model.Symbols.GetSize() &&
                model.Symbols[shape.Symbol].NameToken < preprocessed.Tokens.GetSize())
            {
                append(GetTokenSpelling(request,
                                        preprocessed,
                                        preprocessed.Tokens[model.Symbols[shape.Symbol].NameToken]));
            }
            break;
    }
    for (usize i = 0; i < dimensionCount; ++i)
    {
        append("[");
        if (dimensions[i] != 0)
        {
            appendNumber(dimensions[i]);
        }
        append("]");
    }
    return text;
}
} // namespace ludus::tooling::shader_language
