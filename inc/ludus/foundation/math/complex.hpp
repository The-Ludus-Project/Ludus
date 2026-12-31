#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/status.hpp>

namespace ludus::foundation::math
{
/// Cartesian complex number, zero by default. Use Complex32 or Complex64 for the component precision.
/// Arithmetic assumes finite inputs and representable intermediates unless a checked operation is used.
template <class Scalar>
struct ComplexValue final
{
    Scalar Real = 0;      ///< Coefficient of one.
    Scalar Imaginary = 0; ///< Coefficient of i, where i squared is -1.
};

/// Two IEEE binary32 components, real first.
using Complex32 = ComplexValue<float32>;
/// Two IEEE binary64 components, real first.
using Complex64 = ComplexValue<float64>;
static_assert(sizeof(Complex32) == 2 * sizeof(float32));
static_assert(sizeof(Complex64) == 2 * sizeof(float64));

/// Sum in Cartesian coordinates.
template <class Scalar>
[[nodiscard]] LUDUS_INLINE constexpr ComplexValue<Scalar> AddComplex(ComplexValue<Scalar> first,
                                                                     ComplexValue<Scalar> second) noexcept
{
    return {first.Real + second.Real, first.Imaginary + second.Imaginary};
}

/// First minus second in Cartesian coordinates.
template <class Scalar>
[[nodiscard]] LUDUS_INLINE constexpr ComplexValue<Scalar> SubtractComplex(ComplexValue<Scalar> first,
                                                                          ComplexValue<Scalar> second) noexcept
{
    return {first.Real - second.Real, first.Imaginary - second.Imaginary};
}

/// Product without conjugation.
template <class Scalar>
[[nodiscard]] LUDUS_INLINE constexpr ComplexValue<Scalar> MultiplyComplex(ComplexValue<Scalar> first,
                                                                          ComplexValue<Scalar> second) noexcept
{
    return {first.Real * second.Real - first.Imaginary * second.Imaginary,
            first.Real * second.Imaginary + first.Imaginary * second.Real};
}

/// Multiply both components by a real factor.
template <class Scalar>
[[nodiscard]] LUDUS_INLINE constexpr ComplexValue<Scalar> ScaleComplex(ComplexValue<Scalar> value,
                                                                       Scalar factor) noexcept
{
    return {value.Real * factor, value.Imaginary * factor};
}

/// Reflect across the real axis.
template <class Scalar>
[[nodiscard]] LUDUS_INLINE constexpr ComplexValue<Scalar> ConjugateComplex(ComplexValue<Scalar> value) noexcept
{
    return {value.Real, -value.Imaginary};
}

/// Squared modulus. The square can overflow or underflow even when the modulus is representable.
template <class Scalar>
[[nodiscard]] LUDUS_INLINE constexpr Scalar ComputeComplexSquaredMagnitude(ComplexValue<Scalar> value) noexcept
{
    return value.Real * value.Real + value.Imaginary * value.Imaginary;
}

/// Euclidean modulus scaled before squaring to avoid intermediate overflow and underflow.
template <class Scalar>
[[nodiscard]] Scalar ComputeComplexMagnitude(ComplexValue<Scalar> value) noexcept
{
    const Scalar scale = Max(Abs(value.Real), Abs(value.Imaginary));
    if (scale == 0)
    {
        return 0;
    }
    return scale *
           Sqrt(ComputeComplexSquaredMagnitude(ComplexValue<Scalar>{value.Real / scale, value.Imaginary / scale}));
}

/// Argument in (-pi, pi] radians. Both signs of imaginary zero give pi on the negative real axis and zero at the
/// origin.
template <class Scalar>
[[nodiscard]] Scalar ComputeComplexPhase(ComplexValue<Scalar> value) noexcept
{
    if (value.Imaginary == 0)
    {
        return value.Real < 0 ? static_cast<Scalar>(kPi) : 0;
    }
    return Atan2(value.Imaginary, value.Real);
}

/// Construct radius times exp(i phase) for nonnegative radius and phase in radians.
template <class Scalar>
[[nodiscard]] ComplexValue<Scalar> MakeComplexPolar(Scalar radius, Scalar phase) noexcept
{
    return {radius * Cos(phase), radius * Sin(phase)};
}

/// Natural exponential. The imaginary component is in radians and exp(real) must be representable.
template <class Scalar>
[[nodiscard]] ComplexValue<Scalar> ComputeComplexExponential(ComplexValue<Scalar> value) noexcept
{
    return MakeComplexPolar(static_cast<Scalar>(Exp(static_cast<float64>(value.Real))), value.Imaginary);
}

/// Principal square root with nonnegative real part. On the negative real axis choose positive imaginary, even for -0.
template <class Scalar>
[[nodiscard]] ComplexValue<Scalar> ComputeComplexSquareRoot(ComplexValue<Scalar> value) noexcept
{
    const Scalar scale = Max(Abs(value.Real), Abs(value.Imaginary));
    if (scale == 0)
    {
        return {};
    }
    const ComplexValue<Scalar> reduced{value.Real / scale, value.Imaginary / scale};
    // Solve for the larger component first, then use 2xy = Im(z) to avoid cancellation.
    const Scalar major = Sqrt(scale) * Sqrt((Sqrt(ComputeComplexSquaredMagnitude(reduced)) + Abs(reduced.Real)) / 2);
    if (value.Real >= 0)
    {
        return {major, value.Imaginary / (2 * major)};
    }
    return {Abs(value.Imaginary) / (2 * major), value.Imaginary < 0 ? -major : major};
}

/// Quotient for finite inputs and a nonzero denominator. Normalize before squaring and allow headroom for the sum.
/// Components below the precision of the normalized operands can underflow. Use TryDivideComplex at input boundaries.
template <class Scalar>
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): division uses conventional numerator / denominator order.
[[nodiscard]] ComplexValue<Scalar> DivideComplex(ComplexValue<Scalar> numerator,
                                                 ComplexValue<Scalar> denominator) noexcept
{
    const Scalar scale = Max(Abs(denominator.Real), Abs(denominator.Imaginary));
    const ComplexValue<Scalar> reduced{denominator.Real / scale, denominator.Imaginary / scale};
    const Scalar power = ComputeComplexSquaredMagnitude(reduced);
    if (scale >= 1)
    {
        numerator = {numerator.Real / scale, numerator.Imaginary / scale};
    }
    const ComplexValue<Scalar> factor{reduced.Real / power, -reduced.Imaginary / power};
    const ComplexValue<Scalar> result = MultiplyComplex(numerator, factor);
    if (scale >= 1)
    {
        return result;
    }
    return {result.Real / scale, result.Imaginary / scale};
}

/// Preserve outResult on NonFiniteInput, Degenerate (zero divisor) or OutOfRange (nonfinite quotient).
/// Success permits rounding and gradual underflow.
template <class Scalar>
[[nodiscard]] MathStatus TryDivideComplex(ComplexValue<Scalar> numerator,
                                          ComplexValue<Scalar> denominator,
                                          ComplexValue<Scalar>& outResult) noexcept
{
    if (IsFinite(numerator.Real) == false || IsFinite(numerator.Imaginary) == false ||
        IsFinite(denominator.Real) == false || IsFinite(denominator.Imaginary) == false)
    {
        return MathStatus::NonFiniteInput;
    }
    if (denominator.Real == 0 && denominator.Imaginary == 0)
    {
        return MathStatus::Degenerate;
    }
    const ComplexValue<Scalar> result = DivideComplex(numerator, denominator);
    if (IsFinite(result.Real) == false || IsFinite(result.Imaginary) == false)
    {
        return MathStatus::OutOfRange;
    }
    outResult = result;
    return MathStatus::Success;
}
} // namespace ludus::foundation::math
