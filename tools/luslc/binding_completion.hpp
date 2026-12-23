// Same-name completion of a call argument: `queries <=> queries` for a parameter and a caller's
// variable that share their name (docs/architecture/shading-language.md#directional-argument-bindings).
#pragma once

#include "signature_text.hpp"
#include "support.hpp"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/tooling/shader_language/preprocessor.hpp>
#include <ludus/tooling/shader_language/semantic.hpp>

#include <string_view>

namespace ludus::tools::luslc
{
/// Bindings one completion answer offers, and the most parameter names it tries.
inline constexpr usize MAX_BINDING_SUGGESTIONS = 16;

/// The argument being written and the checked document that holds it.
struct BindingQuery final
{
    /// The document's snapshot; file 0 is the document.
    const language::PreprocessRequest& Request;
    /// Preprocessing and model of the snapshot, which supply the callee's overloads and the names of
    /// variables. The document may have been repaired to parse.
    const language::PreprocessResult& Preprocessed;
    const language::SemanticModel& Model;
    /// Options the document is checked with.
    language::CheckOptions Options;
    /// The document's text as the author has it.
    std::string_view Text;
    /// The call around the caret in Text.
    const CallSite& Site;
    /// Byte offset of the caret in Text.
    usize Caret = 0;
};

/// One binding that completes the argument.
struct BindingSuggestion final
{
    /// The name of both the parameter and the variable; points into the query's snapshot.
    std::string_view Name;
    /// The declared direction, which selects the operator.
    language::ParameterDirection Direction = language::ParameterDirection::In;
    /// The parameter in the query's model, or NO_SYMBOL for a built-in function.
    uint32 Parameter = language::NO_SYMBOL;
};

/// The operator that binds an argument to a parameter of `direction`: `=`, `=>` or `<=>`.
[[nodiscard]] std::string_view GetBindingOperator(language::ParameterDirection direction) noexcept;

/// @brief Find the complete bindings that may replace the name before the caret.
///
/// Each suggestion names an unbound parameter that starts with the typed prefix, ignoring case, and a
/// visible variable with the same spelling. The checker decides: a private copy of the document with
/// the binding written must resolve the call to one overload and report no error in it, so access,
/// initialization, type and overlap rules all apply. Arguments still missing from the call are
/// allowed. When errors elsewhere keep the flow rules from running, the copy ends at the call; when
/// they still do not run, nothing is suggested.
/// @param query The argument and its document.
/// @param outSuggestions Receives the suggestions in declaration order.
/// @return Their count; zero when the caret does not end a name that is the whole argument.
[[nodiscard]] usize
FindBindingSuggestions(const BindingQuery& query,
                       StaticArray<BindingSuggestion, MAX_BINDING_SUGGESTIONS>& outSuggestions) noexcept;
} // namespace ludus::tools::luslc
