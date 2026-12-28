#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/tooling/shader_language/token.hpp>

namespace ludus::tooling::shader_language::internal
{
using foundation::uint32;

/// Binary operator precedences from C; higher binds tighter.
constexpr uint32 PRECEDENCE_LOGICAL_OR = 1;
constexpr uint32 PRECEDENCE_LOGICAL_AND = 2;
constexpr uint32 PRECEDENCE_BITWISE_OR = 3;
constexpr uint32 PRECEDENCE_BITWISE_XOR = 4;
constexpr uint32 PRECEDENCE_BITWISE_AND = 5;
constexpr uint32 PRECEDENCE_EQUALITY = 6;
constexpr uint32 PRECEDENCE_RELATIONAL = 7;
constexpr uint32 PRECEDENCE_SHIFT = 8;
constexpr uint32 PRECEDENCE_ADDITIVE = 9;
constexpr uint32 PRECEDENCE_MULTIPLICATIVE = 10;

/// Precedence of a binary operator, or zero for a token that is not one.
[[nodiscard]] constexpr uint32 GetPrecedence(Punctuator symbol) noexcept
{
    switch (symbol)
    {
        case Punctuator::PipePipe:
            return PRECEDENCE_LOGICAL_OR;
        case Punctuator::AmpersandAmpersand:
            return PRECEDENCE_LOGICAL_AND;
        case Punctuator::Pipe:
            return PRECEDENCE_BITWISE_OR;
        case Punctuator::Caret:
            return PRECEDENCE_BITWISE_XOR;
        case Punctuator::Ampersand:
            return PRECEDENCE_BITWISE_AND;
        case Punctuator::EqualEqual:
        case Punctuator::ExclamationEqual:
            return PRECEDENCE_EQUALITY;
        case Punctuator::Less:
        case Punctuator::LessEqual:
        case Punctuator::Greater:
        case Punctuator::GreaterEqual:
            return PRECEDENCE_RELATIONAL;
        case Punctuator::LessLess:
        case Punctuator::GreaterGreater:
            return PRECEDENCE_SHIFT;
        case Punctuator::Plus:
        case Punctuator::Minus:
            return PRECEDENCE_ADDITIVE;
        case Punctuator::Star:
        case Punctuator::Slash:
        case Punctuator::Percent:
            return PRECEDENCE_MULTIPLICATIVE;
        default:
            return 0;
    }
}

[[nodiscard]] constexpr bool IsAssignmentOperator(Punctuator symbol) noexcept
{
    switch (symbol)
    {
        case Punctuator::Equal:
        case Punctuator::PlusEqual:
        case Punctuator::MinusEqual:
        case Punctuator::StarEqual:
        case Punctuator::SlashEqual:
        case Punctuator::PercentEqual:
        case Punctuator::AmpersandEqual:
        case Punctuator::PipeEqual:
        case Punctuator::CaretEqual:
        case Punctuator::LessLessEqual:
        case Punctuator::GreaterGreaterEqual:
            return true;
        default:
            return false;
    }
}

} // namespace ludus::tooling::shader_language::internal
