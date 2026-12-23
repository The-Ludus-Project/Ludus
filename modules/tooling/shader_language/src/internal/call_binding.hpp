#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/tooling/shader_language/limits.hpp>
#include <ludus/tooling/shader_language/syntax.hpp>

#include "type_table.hpp"

#include <string_view>

namespace ludus::tooling::shader_language::internal
{
/// One call argument as the binder sees it.
struct ArgumentFacts final
{
    /// Spelling of the parameter name of a named argument; empty for a positional one.
    std::string_view Name;
    /// Checked type of the value, or NO_TYPE for a designated initializer awaiting its target.
    foundation::uint32 Type = NO_TYPE;
};

/// ParameterFacts::TypeParameter of a parameter whose type is not a template parameter.
inline constexpr foundation::uint32 NO_TYPE_PARAMETER = 0xffffffffU;

/// One parameter of a candidate function.
struct ParameterFacts final
{
    std::string_view Name;
    foundation::uint32 Type = NO_TYPE;
    bool HasDefault = false;
    /// True when the parameter type is a struct that a designated initializer can build.
    bool CanTakeInitializer = false;
    /// Position of the candidate's template parameter that is this parameter's type, or
    /// NO_TYPE_PARAMETER; such a parameter deduces that template argument.
    foundation::uint32 TypeParameter = NO_TYPE_PARAMETER;
    /// Out or Inout when a label may still carry that direction as a prefix, `outRadiance` for
    /// `radiance`. The checker reports such a label or leaves it to the migration.
    ParameterDirection PrefixDirection = ParameterDirection::Unmarked;
    /// True when a label may also omit the prefix that the parameter still has, `radiance` for
    /// `outRadiance`: a migration reads new helpers beside older ones that it has yet to rename.
    bool CanOmitPrefix = false;
    /// True for a `bool`, whose name reads as a question without the prefix.
    bool IsBoolean = false;
};

/// Why a candidate does not accept the arguments.
enum class BindingFailure : foundation::uint8
{
    None,             ///< The candidate is viable.
    TooManyArguments, ///< More positional arguments than parameters.
    UnknownName,      ///< A named argument matches no parameter; FailingArgument says which.
    Duplicate,        ///< Two arguments bind one parameter; FailingArgument is the second.
    Missing,          ///< FailingParameter has no argument and no default.
    TypeMismatch,     ///< FailingArgument does not convert to FailingParameter.
};

/// Outcome of binding one call to one candidate.
struct BindingResult final
{
    BindingFailure Failure = BindingFailure::None;
    foundation::uint32 FailingArgument = 0;
    foundation::uint32 FailingParameter = 0;
    /// Untyped constants that had to adapt; fewer is a better match.
    foundation::uint32 ConversionCount = 0;
    /// A label and its parameter differ by a direction prefix; an overload whose own names match wins.
    bool HasPrefixedLabel = false;
    /// Parameter index each argument binds to.
    foundation::StaticArray<foundation::uint32, MAX_FUNCTION_PARAMETERS> ParameterOfArgument{};
    /// Deduced template arguments, NO_TYPE where no argument deduced one.
    foundation::StaticArray<foundation::uint32, MAX_TEMPLATE_PARAMETERS> TypeArguments{};
};

/// Match an external input array's inferred length using the concrete argument shape.
[[nodiscard]] bool MatchesInferredArrayLength(foundation::BorrowedView<const SemanticType> types,
                                              foundation::uint32 from,
                                              foundation::uint32 to) noexcept;

/// True when a value of `from` may initialize `to` without an explicit conversion.
[[nodiscard]] bool IsImplicitlyConvertible(foundation::BorrowedView<const SemanticType> types,
                                           foundation::uint32 from,
                                           foundation::uint32 to) noexcept;

/// Full diagnostic breakdown of how one candidate overload failed to match a call.
struct CandidateFailureSummary final
{
    foundation::uint32 MatchedArguments = 0;
    foundation::uint32 UnknownNameCount = 0;
    foundation::uint32 DuplicateCount = 0;
    foundation::uint32 TooManyCount = 0;
    foundation::uint32 TypeMismatchCount = 0;
    foundation::uint32 MissingRequiredCount = 0;
    foundation::uint32 FirstUnknownArgument = 0;
    foundation::uint32 FirstDuplicateArgument = 0;
    foundation::uint32 FirstDuplicateParameter = 0;
    foundation::uint32 FirstTooManyArgument = 0;
    foundation::uint32 FirstTypeMismatchArgument = 0;
    foundation::uint32 FirstTypeMismatchParameter = 0;
    foundation::uint32 FirstMissingParameter = 0;
    foundation::StaticArray<bool, MAX_FUNCTION_PARAMETERS> IsParameterBound{};
};

/// @brief Bind arguments to a candidate's parameters: positional first, then by name.
///
/// A label binds the parameter of exactly that name, else the one whose name it was before the
/// direction prefix was dropped; see ParameterFacts::PrefixDirection and CanOmitPrefix.
/// @pre At most MAX_FUNCTION_PARAMETERS arguments and parameters.
[[nodiscard]] bool BindArguments(foundation::BorrowedView<const ArgumentFacts> arguments,
                                 foundation::BorrowedView<const ParameterFacts> parameters,
                                 foundation::BorrowedView<const SemanticType> types,
                                 BindingResult& outResult) noexcept;

/// @brief Evaluate every argument and required parameter against one candidate without stopping at
/// the first failure, so multi-overload diagnostics can rank near-miss candidates.
/// @pre At most MAX_FUNCTION_PARAMETERS arguments and parameters.
void EvaluateCandidateFailure(foundation::BorrowedView<const ArgumentFacts> arguments,
                              foundation::BorrowedView<const ParameterFacts> parameters,
                              foundation::BorrowedView<const SemanticType> types,
                              CandidateFailureSummary& outSummary) noexcept;
} // namespace ludus::tooling::shader_language::internal
