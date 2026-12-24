#include "internal/call_binding.hpp"

#include "internal/parameter_name.hpp"

namespace ludus::tooling::shader_language::internal
{
using foundation::uint32;
using foundation::usize;

namespace
{
/// No parameter has the name.
constexpr uint32 NO_PARAMETER = 0xffffffffU;

[[nodiscard]] uint32 FindParameter(foundation::BorrowedView<const ParameterFacts> parameters,
                                   std::string_view label) noexcept
{
    for (usize p = 0; p < parameters.GetSize(); ++p)
    {
        if (parameters[p].Name == label)
        {
            return static_cast<uint32>(p);
        }
    }
    for (usize p = 0; p < parameters.GetSize(); ++p)
    {
        if (IsPrefixedNameOf(label, parameters[p].Name, parameters[p].PrefixDirection, parameters[p].IsBoolean) == true)
        {
            return static_cast<uint32>(p);
        }
    }
    for (usize p = 0; p < parameters.GetSize(); ++p)
    {
        if (parameters[p].CanOmitPrefix == true &&
            IsPrefixedNameOf(parameters[p].Name, label, parameters[p].PrefixDirection, parameters[p].IsBoolean) == true)
        {
            return static_cast<uint32>(p);
        }
    }
    return NO_PARAMETER;
}
} // namespace

bool MatchesInferredArrayLength(foundation::BorrowedView<const SemanticType> types, uint32 from, uint32 to) noexcept
{
    if (from == NO_TYPE || to == NO_TYPE)
    {
        return false;
    }
    const SemanticType& source = types[from];
    const SemanticType& target = types[to];
    return source.Kind == TypeKind::Array && target.Kind == TypeKind::Array && source.Count != 0 && target.Count == 0 &&
           source.Element == target.Element;
}

bool IsImplicitlyConvertible(foundation::BorrowedView<const SemanticType> types, uint32 from, uint32 to) noexcept
{
    if (from == to || MatchesInferredArrayLength(types, from, to) == true)
    {
        return true;
    }
    const SemanticType& source = types[from];
    const SemanticType& target = types[to];
    if (source.Kind == TypeKind::Error || target.Kind == TypeKind::Error)
    {
        return true;
    }
    if (target.Kind != TypeKind::Scalar)
    {
        return false;
    }
    if (source.Kind == TypeKind::UntypedInteger)
    {
        return target.Scalar != ScalarKind::Bool;
    }
    if (source.Kind == TypeKind::UntypedFloat)
    {
        return IsFloatScalar(target.Scalar);
    }
    return false;
}

bool BindArguments(foundation::BorrowedView<const ArgumentFacts> arguments,
                   foundation::BorrowedView<const ParameterFacts> parameters,
                   foundation::BorrowedView<const SemanticType> types,
                   BindingResult& outResult) noexcept
{
    outResult = BindingResult{};
    for (uint32& typeArgument : outResult.TypeArguments)
    {
        typeArgument = NO_TYPE;
    }
    foundation::StaticArray<bool, MAX_FUNCTION_PARAMETERS> isBound{};
    uint32 positional = 0;
    for (usize i = 0; i < arguments.GetSize(); ++i)
    {
        const ArgumentFacts& argument = arguments[i];
        uint32 parameter = 0;
        if (argument.Name.empty() == true)
        {
            parameter = positional;
            ++positional;
            if (parameter >= parameters.GetSize())
            {
                outResult.Failure = BindingFailure::TooManyArguments;
                outResult.FailingArgument = static_cast<uint32>(i);
                return false;
            }
        }
        else
        {
            parameter = FindParameter(parameters, argument.Name);
            if (parameter == NO_PARAMETER)
            {
                outResult.Failure = BindingFailure::UnknownName;
                outResult.FailingArgument = static_cast<uint32>(i);
                return false;
            }
            outResult.HasPrefixedLabel =
                outResult.HasPrefixedLabel == true || parameters[parameter].Name != argument.Name;
        }
        if (isBound[parameter] == true)
        {
            outResult.Failure = BindingFailure::Duplicate;
            outResult.FailingArgument = static_cast<uint32>(i);
            return false;
        }
        isBound[parameter] = true;
        outResult.ParameterOfArgument[i] = parameter;
        const ParameterFacts& target = parameters[parameter];
        if (argument.Type == NO_TYPE)
        {
            if (target.CanTakeInitializer == false)
            {
                outResult.Failure = BindingFailure::TypeMismatch;
                outResult.FailingParameter = parameter;
                outResult.FailingArgument = static_cast<uint32>(i);
                return false;
            }
            continue;
        }
        if (target.TypeParameter != NO_TYPE_PARAMETER && target.TypeParameter < MAX_TEMPLATE_PARAMETERS)
        {
            // A template parameter takes the argument's type: a concrete value of one type, the same
            // for every argument it types. Untyped constants have no type to deduce.
            const TypeKind kind = types[argument.Type].Kind;
            uint32& deduced = outResult.TypeArguments[target.TypeParameter];
            if (kind == TypeKind::UntypedInteger || kind == TypeKind::UntypedFloat ||
                (deduced != NO_TYPE && deduced != argument.Type))
            {
                outResult.Failure = BindingFailure::TypeMismatch;
                outResult.FailingParameter = parameter;
                outResult.FailingArgument = static_cast<uint32>(i);
                return false;
            }
            deduced = argument.Type;
            continue;
        }
        if (IsImplicitlyConvertible(types, argument.Type, target.Type) == false)
        {
            outResult.Failure = BindingFailure::TypeMismatch;
            outResult.FailingParameter = parameter;
            outResult.FailingArgument = static_cast<uint32>(i);
            return false;
        }
        if (argument.Type != target.Type)
        {
            ++outResult.ConversionCount;
        }
    }
    for (usize p = 0; p < parameters.GetSize(); ++p)
    {
        if (isBound[p] == false && parameters[p].HasDefault == false)
        {
            outResult.Failure = BindingFailure::Missing;
            outResult.FailingParameter = static_cast<uint32>(p);
            return false;
        }
    }
    return true;
}

void EvaluateCandidateFailure(foundation::BorrowedView<const ArgumentFacts> arguments,
                              foundation::BorrowedView<const ParameterFacts> parameters,
                              foundation::BorrowedView<const SemanticType> types,
                              CandidateFailureSummary& outSummary) noexcept
{
    outSummary = CandidateFailureSummary{};
    foundation::StaticArray<uint32, MAX_TEMPLATE_PARAMETERS> deducedTypes{};
    for (uint32& deduced : deducedTypes)
    {
        deduced = NO_TYPE;
    }
    uint32 positional = 0;
    for (usize i = 0; i < arguments.GetSize(); ++i)
    {
        const ArgumentFacts& argument = arguments[i];
        uint32 parameter = 0;
        if (argument.Name.empty() == true)
        {
            parameter = positional;
            ++positional;
            if (parameter >= parameters.GetSize())
            {
                if (outSummary.TooManyCount == 0)
                {
                    outSummary.FirstTooManyArgument = static_cast<uint32>(i);
                }
                ++outSummary.TooManyCount;
                continue;
            }
        }
        else
        {
            parameter = FindParameter(parameters, argument.Name);
            if (parameter == NO_PARAMETER)
            {
                if (outSummary.UnknownNameCount == 0)
                {
                    outSummary.FirstUnknownArgument = static_cast<uint32>(i);
                }
                ++outSummary.UnknownNameCount;
                continue;
            }
        }
        if (outSummary.IsParameterBound[parameter] == true)
        {
            if (outSummary.DuplicateCount == 0)
            {
                outSummary.FirstDuplicateArgument = static_cast<uint32>(i);
                outSummary.FirstDuplicateParameter = parameter;
            }
            ++outSummary.DuplicateCount;
            continue;
        }
        outSummary.IsParameterBound[parameter] = true;
        const ParameterFacts& target = parameters[parameter];
        bool isTypeMatch = true;
        if (argument.Type == NO_TYPE)
        {
            isTypeMatch = target.CanTakeInitializer == true;
        }
        else if (target.TypeParameter != NO_TYPE_PARAMETER && target.TypeParameter < MAX_TEMPLATE_PARAMETERS)
        {
            const TypeKind kind = types[argument.Type].Kind;
            uint32& deduced = deducedTypes[target.TypeParameter];
            if (kind == TypeKind::UntypedInteger || kind == TypeKind::UntypedFloat ||
                (deduced != NO_TYPE && deduced != argument.Type))
            {
                isTypeMatch = false;
            }
            else
            {
                deduced = argument.Type;
            }
        }
        else
        {
            isTypeMatch = IsImplicitlyConvertible(types, argument.Type, target.Type) == true;
        }
        if (isTypeMatch == false)
        {
            if (outSummary.TypeMismatchCount == 0)
            {
                outSummary.FirstTypeMismatchArgument = static_cast<uint32>(i);
                outSummary.FirstTypeMismatchParameter = parameter;
            }
            ++outSummary.TypeMismatchCount;
        }
        else
        {
            ++outSummary.MatchedArguments;
        }
    }
    for (usize p = 0; p < parameters.GetSize(); ++p)
    {
        if (outSummary.IsParameterBound[p] == false && parameters[p].HasDefault == false)
        {
            if (outSummary.MissingRequiredCount == 0)
            {
                outSummary.FirstMissingParameter = static_cast<uint32>(p);
            }
            ++outSummary.MissingRequiredCount;
        }
    }
}
} // namespace ludus::tooling::shader_language::internal
