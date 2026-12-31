#pragma once

// Explicit extended-precision scalar: an unevaluated sum (High + Low) of two
// IEEE binary32 values maintained in canonical non-overlapping form
// (|Low| <= 0.5 ulp(High)) via error-free transformations built on fma.
//
// Gives ~48 significant bits (relative unit roundoff u^2 = 2^-48) within the
// binary32 exponent range (full precision for normal operands and results with
// 2^-102 <= |x| <= 2^126). Distinct from float64 and Complex64; never used as
// an implicit stand-in.
//
// References:
// - T. J. Dekker, "A floating-point technique for extending the available
//   precision", Numerische Mathematik 18(3), 224-242, 1971.
//   https://doi.org/10.1007/BF01397083
// - D. E. Knuth, "The Art of Computer Programming", Vol. 2, 3rd ed., §4.2.2
//   (Theorem B, TwoSum).
// - Y. Hida, X. S. Li, D. H. Bailey, "Algorithms for quad-double precision
//   floating point arithmetic", ARITH-15, pp. 155-162, 2001.
//   https://doi.org/10.1109/ARITH.2001.930115
// - M. Joldes, J.-M. Muller, V. Popescu, "Tight and rigorous error bounds for
//   basic building blocks of double-word arithmetic", ACM TOMS 44(2), Art. 15,
//   2017. https://doi.org/10.1145/3121432

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/complex.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::foundation::math
{
/// Unevaluated sum High + Low of two IEEE binary32 values (~48 significant bits).
/// Operations assume canonical form (|Low| <= 0.5 ulp(High)); construct via MakeDoubleFloat.
struct DoubleFloat final
{
    float32 High = 0.0F; ///< Correctly rounded binary32 approximation of the value.
    float32 Low = 0.0F;  ///< Residual error term satisfying |Low| <= 0.5 ulp(High) for normal finite values.
};
static_assert(sizeof(DoubleFloat) == 2 * sizeof(float32));

/// Pi split into two IEEE binary32 parts (residual error 3.43e-15).
inline constexpr DoubleFloat DOUBLE_FLOAT_PI{0x1.921fb6p+1F, -0x1.777a5cp-24F};
/// Full turn (2 * pi) split into two IEEE binary32 parts (residual error 6.86e-15).
inline constexpr DoubleFloat DOUBLE_FLOAT_TAU{0x1.921fb6p+2F, -0x1.777a5cp-23F};
/// Quarter turn (pi / 2) split into two IEEE binary32 parts (residual error 1.72e-15).
inline constexpr DoubleFloat DOUBLE_FLOAT_HALF_PI{0x1.921fb6p+0F, -0x1.777a5cp-25F};

/// Exact conversion from a single binary32 value (error 0).
[[nodiscard]] LUDUS_INLINE constexpr DoubleFloat MakeDoubleFloat(float32 value) noexcept
{
    return {value, 0.0F};
}

/// Construct a canonical DoubleFloat from two binary32 parts using Knuth's TwoSum.
/// Exact when high + low does not overflow binary32; if low is zero, returns {high, 0} unchanged.
[[nodiscard]] DoubleFloat MakeDoubleFloat(float32 high, float32 low) noexcept;

/// Exact difference of two binary32 values using Knuth's TwoSum (error 0 when finite and no overflow).
[[nodiscard]] DoubleFloat SubtractFloat32Exact(float32 first, float32 second) noexcept;

/// Round a DoubleFloat to a single binary32 value (High + Low; exact for canonical normal inputs at High).
[[nodiscard]] LUDUS_INLINE constexpr float32 RoundDoubleFloatToFloat32(DoubleFloat value) noexcept
{
    return value.High + value.Low;
}

/// Exact additive inverse.
[[nodiscard]] LUDUS_INLINE constexpr DoubleFloat NegateDoubleFloat(DoubleFloat value) noexcept
{
    return {-value.High, -value.Low};
}

/// Exact magnitude for canonical values (flips both parts when the value is negative).
[[nodiscard]] LUDUS_INLINE constexpr DoubleFloat ComputeDoubleFloatAbs(DoubleFloat value) noexcept
{
    if (value.High < 0.0F || (value.High == 0.0F && value.Low < 0.0F))
    {
        return NegateDoubleFloat(value);
    }
    return value;
}

/// Sum of two DoubleFloat values (Joldes-Muller-Popescu Algorithm 6, AccurateDWPlusDW).
/// Relative error <= 3 u^2 + 13 u^3 (u = 2^-24, ~3 ulps of DoubleFloat).
[[nodiscard]] DoubleFloat AddDoubleFloat(DoubleFloat first, DoubleFloat second) noexcept;

/// Sum of a DoubleFloat and a binary32 value (Joldes-Muller-Popescu Algorithm 4, DWPlusFP).
/// Relative error <= 2 u^2 (~2 ulps of DoubleFloat).
[[nodiscard]] DoubleFloat AddDoubleFloat(DoubleFloat first, float32 second) noexcept;

/// Difference of two DoubleFloat values (AccurateDWPlusDW with negated second operand).
/// Relative error <= 3 u^2 + 13 u^3 (~3 ulps of DoubleFloat).
[[nodiscard]] DoubleFloat SubtractDoubleFloat(DoubleFloat first, DoubleFloat second) noexcept;

/// Difference of a DoubleFloat and a binary32 value (DWPlusFP with negated second operand).
/// Relative error <= 2 u^2 (~2 ulps of DoubleFloat).
[[nodiscard]] DoubleFloat SubtractDoubleFloat(DoubleFloat first, float32 second) noexcept;

/// Product of two DoubleFloat values using FMA (Joldes-Muller-Popescu Algorithm 12, DWTimesDW3).
/// Relative error <= 4 u^2 (~4 ulps of DoubleFloat).
[[nodiscard]] DoubleFloat MultiplyDoubleFloat(DoubleFloat first, DoubleFloat second) noexcept;

/// Product of a DoubleFloat and a binary32 value using FMA (Joldes-Muller-Popescu Algorithm 8, DWTimesFP1).
/// Relative error <= 2 u^2 (~2 ulps of DoubleFloat).
[[nodiscard]] DoubleFloat MultiplyDoubleFloat(DoubleFloat first, float32 second) noexcept;

/// Quotient of two DoubleFloat values using FMA (Joldes-Muller-Popescu Algorithm 17, DWDivDW2 with exact residual).
/// Requires nonzero denominator; relative error <= 10 u^2 (~10 ulps of DoubleFloat) for normal finite operands.
[[nodiscard]] DoubleFloat DivideDoubleFloat(DoubleFloat numerator, DoubleFloat denominator) noexcept;

/// Quotient of a DoubleFloat and a binary32 value using FMA (Joldes-Muller-Popescu Algorithm 15, DWDivFP).
/// Requires nonzero denominator; relative error <= 3 u^2 (~3 ulps of DoubleFloat) for normal finite operands.
[[nodiscard]] DoubleFloat DivideDoubleFloat(DoubleFloat numerator, float32 denominator) noexcept;

/// Principal square root of a nonnegative DoubleFloat (one Newton refinement from binary32 sqrt).
/// Returns {0, 0} for zero and NaN for negative inputs. Relative error <= 2 u^2 with correctly rounded binary32 sqrt.
[[nodiscard]] DoubleFloat ComputeDoubleFloatSquareRoot(DoubleFloat value) noexcept;

/// Euclidean distance between two binary32 3D positions computed in DoubleFloat.
/// Intermediate squared components must fit in binary32 finite range without overflowing.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): explicit Cartesian coordinates (first xyz, second xyz).
[[nodiscard]] DoubleFloat ComputeDoubleFloatDistance(float32 firstX,
                                                     float32 firstY,
                                                     float32 firstZ,
                                                     float32 secondX,
                                                     float32 secondY,
                                                     float32 secondZ) noexcept;
// NOLINTEND(bugprone-easily-swappable-parameters)

/// Fractional cycles of distance / wavelength in [0, 1).
/// Preserves ~(48 - log2(distance / wavelength)) fractional bits for positive finite inputs below 2^48 cycles.
[[nodiscard]] DoubleFloat ComputeDoubleFloatFractionalCycles(DoubleFloat distance, DoubleFloat wavelength) noexcept;

/// Unit phasor exp(+i * 2 * pi * cycles) = (cos, sin) as Complex32.
/// Reduces cycles to [-0.125, 0.125] before multiplying by DoubleFloat tau, avoiding cancellation near cardinal angles.
[[nodiscard]] Complex32 EvaluateDoubleFloatPhase(DoubleFloat cycles) noexcept;

/// True when two canonical DoubleFloat values are numerically equal (IEEE semantics: -0 == +0, NaN is false).
[[nodiscard]] LUDUS_INLINE constexpr bool IsDoubleFloatEqual(DoubleFloat first, DoubleFloat second) noexcept
{
    return first.High == second.High && first.Low == second.Low;
}

/// True when canonical first < second (false if either operand is NaN).
[[nodiscard]] LUDUS_INLINE constexpr bool IsDoubleFloatLess(DoubleFloat first, DoubleFloat second) noexcept
{
    return first.High < second.High || (first.High == second.High && first.Low < second.Low);
}

/// True when canonical first <= second (false if either operand is NaN).
[[nodiscard]] LUDUS_INLINE constexpr bool IsDoubleFloatLessOrEqual(DoubleFloat first, DoubleFloat second) noexcept
{
    return first.High < second.High || (first.High == second.High && first.Low <= second.Low);
}

/// True when canonical first > second (false if either operand is NaN).
[[nodiscard]] LUDUS_INLINE constexpr bool IsDoubleFloatGreater(DoubleFloat first, DoubleFloat second) noexcept
{
    return IsDoubleFloatLess(second, first);
}

/// True when canonical first >= second (false if either operand is NaN).
[[nodiscard]] LUDUS_INLINE constexpr bool IsDoubleFloatGreaterOrEqual(DoubleFloat first, DoubleFloat second) noexcept
{
    return IsDoubleFloatLessOrEqual(second, first);
}

/// Three-way comparison of canonical DoubleFloat values: -1 (less), 0 (equal or unordered NaN), 1 (greater).
[[nodiscard]] LUDUS_INLINE constexpr int32 CompareDoubleFloat(DoubleFloat first, DoubleFloat second) noexcept
{
    if (IsDoubleFloatLess(first, second) == true)
    {
        return -1;
    }
    if (IsDoubleFloatGreater(first, second) == true)
    {
        return 1;
    }
    return 0;
}
} // namespace ludus::foundation::math
