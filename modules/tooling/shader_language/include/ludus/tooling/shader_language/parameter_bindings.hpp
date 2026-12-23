#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/tooling/shader_language/diagnostic.hpp>
#include <ludus/tooling/shader_language/preprocessor.hpp>
#include <ludus/tooling/shader_language/semantic.hpp>
#include <ludus/tooling/shader_language/status.hpp>
#include <ludus/tooling/shader_language/syntax.hpp>

#include <string_view>

/// @file
/// Resolved parameters and call arguments of a checked LUSL translation unit, for editors and
/// migration tools; see "Parameter bindings" in docs/modules/tooling/shader-language.md.
namespace ludus::tooling::shader_language
{
/// @brief Contiguous text an author wrote.
struct SourceSpan final
{
    /// Where the text starts; invalid when there is no such text.
    SourceLocation Location;
    /// Size of the text. Zero when it is not contiguous in one file, as when part of it comes from a
    /// macro.
    foundation::uint32 Bytes = 0;
    /// True when the text is in a request file outside every macro expansion, so replacing it changes
    /// only this use.
    bool IsEditable = false;
};

/// What a parameter's name does where it is written.
enum class ParameterUse : foundation::uint8
{
    /// Declares the parameter.
    Declaration,
    /// Names the parameter in its function's body.
    Reference,
    /// Labels a call argument; the caller's value beside it is not an occurrence of the parameter.
    Label,
};

/// @brief One place that writes a parameter's name.
struct ParameterOccurrence final
{
    /// What the name does there.
    ParameterUse Use = ParameterUse::Declaration;
    /// The parameter: a SemanticModel::Symbols index. An instance of a specialized template reports
    /// the template's own parameter.
    foundation::uint32 Parameter = NO_SYMBOL;
    /// The Parameter, Name or Argument syntax node.
    foundation::uint32 Node = NO_NODE;
    /// The name.
    SourceSpan Name;
};

/// @brief One call argument and the parameter it binds.
struct ResolvedArgument final
{
    /// The CallExpression syntax node.
    foundation::uint32 Call = NO_NODE;
    /// The Argument syntax node.
    foundation::uint32 Argument = NO_NODE;
    /// The parameter: a SemanticModel::Symbols index, or NO_SYMBOL for a built-in function, whose
    /// parameters GetBuiltInParameter describes.
    foundation::uint32 Parameter = NO_SYMBOL;
    /// Position of the parameter in its function's declaration.
    foundation::uint32 Position = NO_SYMBOL;
    /// The declared name. Borrows the request text, the preprocessing result or static storage.
    std::string_view Name;
    /// The declared direction, which may differ from the written one in a call with errors.
    ParameterDirection Direction = ParameterDirection::Unmarked;
    /// How the argument is written.
    ArgumentBinding Binding = ArgumentBinding::Positional;
    /// The written parameter name; no text for a positional argument.
    SourceSpan Label;
    /// `=`, `=>` or `<=>`; no text for a positional argument.
    SourceSpan Operator;
    /// An `out` or `inout` mark before the value, if any.
    SourceSpan Mark;
    /// The caller's expression.
    SourceSpan Value;
};

/// @brief The parameters a translation unit names and the arguments its calls bind.
struct ParameterBindings final
{
    /// Every written parameter name, in syntax-node order.
    foundation::Array<ParameterOccurrence> Occurrences;
    /// Every argument bound to a parameter, in syntax-node order.
    foundation::Array<ResolvedArgument> Arguments;
};

/// @brief A parameter of a built-in function whose arguments may be named.
struct BuiltInParameter final
{
    /// The label a named argument writes. Static storage; part of the language.
    std::string_view Name;
    /// In or Out. The destination of an `Interlocked` operation is In: the call names storage that is
    /// updated in place and copies nothing.
    ParameterDirection Direction = ParameterDirection::In;
    /// True when a call may leave the parameter out.
    bool IsOptional = false;
};

/// @brief Describe parameter `position` of built-in function `function`.
///
/// Only the `Interlocked` operations have labels: `destination`, `compare` for the compare
/// operations, `value`, then `original` for the operations that return the previous value.
/// @param function The function's name, such as `InterlockedAdd`.
/// @param position Zero-based position.
/// @param outParameter Receives the parameter; unchanged when the result is false.
/// @return False when `function` has no labelled parameter at `position`.
[[nodiscard]] bool
GetBuiltInParameter(std::string_view function, foundation::uint32 position, BuiltInParameter& outParameter) noexcept;

/// @brief Collect where parameters are named and which parameter each call argument binds.
///
/// Reads the model Check produced and works on a model with errors too: it then holds the calls and
/// names that resolved. The body of a specialized template is reported once, with the facts of its
/// first instance that resolved each node.
/// Deterministic and reentrant.
/// @param request The request given to Preprocess; its file texts must still be alive.
/// @param preprocessed The result the tree was parsed from.
/// @param tree The syntax tree `model` was checked from.
/// @param model The result of Check for `tree`.
/// @param outBindings Receives the bindings; any previous contents are replaced. Its names borrow
/// `request` and `preprocessed`.
/// @return Ready, OutOfMemory (with `outBindings` empty), or InvalidRequest when `model` does not
/// describe `tree`.
[[nodiscard]] Status CollectParameterBindings(const PreprocessRequest& request,
                                              const PreprocessResult& preprocessed,
                                              const SyntaxTree& tree,
                                              const SemanticModel& model,
                                              ParameterBindings& outBindings) noexcept;
} // namespace ludus::tooling::shader_language
