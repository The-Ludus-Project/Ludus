// Double-float (binary32 pair) error-free transformations and arithmetic.
// Compiled with -ffp-contract=off (see CMakeLists.txt) so non-FMA operations
// are never contracted and std::fma remains the sole fused operation.
//
// References:
// - T. J. Dekker (1971), Numerische Mathematik 18(3), 224-242.
// - D. E. Knuth (1998), TAOCP Vol. 2, 3rd ed., §4.2.2 (Theorem B, TwoSum).
// - Y. Hida, X. S. Li, D. H. Bailey (2001), ARITH-15, pp. 155-162.
// - M. Joldes, J.-M. Muller, V. Popescu (2017), ACM TOMS 44(2), Art. 15.

#include <ludus/foundation/math/double_float.hpp>

#include <cmath>
#include <limits>

namespace ludus::foundation::math
{
namespace
{
// Taylor coefficients for cos(theta) and sin(theta) on [-pi/4, pi/4].
// Omitted terms: cos theta^12 / 12! < 1.2e-10, sin theta^11 / 11! < 1.8e-9 (< 0.04 float32 ulp).
constexpr float32 COS_TERM_2 = -1.0F / 2.0F;
constexpr float32 COS_TERM_4 = 1.0F / 24.0F;
constexpr float32 COS_TERM_6 = -1.0F / 720.0F;
constexpr float32 COS_TERM_8 = 1.0F / 40320.0F;
constexpr float32 COS_TERM_10 = -1.0F / 3628800.0F;
constexpr float32 SIN_TERM_3 = -1.0F / 6.0F;
constexpr float32 SIN_TERM_5 = 1.0F / 120.0F;
constexpr float32 SIN_TERM_7 = -1.0F / 5040.0F;
constexpr float32 SIN_TERM_9 = 1.0F / 362880.0F;
constexpr float32 SIN_TERM_11 = -1.0F / 39916800.0F;

constexpr float32 QUARTER_CYCLES_PER_TURN = 4.0F;
constexpr float32 QUARTER_CYCLE = 0.25F;
constexpr uint32 QUADRANT_MASK = 3U;

// Dekker (1971) QuickTwoSum / FastTwoSum. Requires |first| >= |second| (or first == 0).
// NOLINTBEGIN(bugprone-easily-swappable-parameters): ordered pair (larger, smaller).
[[nodiscard]] DoubleFloat ComputeQuickTwoSum(float32 first, float32 second) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const float32 sum = first + second;
    const float32 error = second - (sum - first);
    return {sum, error};
}

// Knuth (1998) TwoSum. No ordering assumption; exact when sum does not overflow.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): symmetric TwoSum operands.
[[nodiscard]] DoubleFloat ComputeTwoSum(float32 first, float32 second) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const float32 sum = first + second;
    const float32 virtualSecond = sum - first;
    const float32 virtualFirst = sum - virtualSecond;
    const float32 errorFirst = first - virtualFirst;
    const float32 errorSecond = second - virtualSecond;
    return {sum, errorFirst + errorSecond};
}

// Hida-Li-Bailey (2001) TwoProduct using correctly rounded FMA.
// Exact unless first * second overflows or falls into subnormal spacing.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): symmetric TwoProduct operands.
[[nodiscard]] DoubleFloat ComputeTwoProduct(float32 first, float32 second) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const float32 product = first * second;
    const float32 error = std::fma(first, second, -product);
    return {product, error};
}

// Exact floor of a canonical DoubleFloat (handles exact integer High with negative Low).
[[nodiscard]] DoubleFloat ComputeFloor(DoubleFloat value) noexcept
{
    const float32 floorHigh = std::floor(value.High);
    float32 floorLow = 0.0F;
    if (floorHigh == value.High)
    {
        floorLow = std::floor(value.Low);
    }
    return MakeDoubleFloat(floorHigh, floorLow);
}

// Wrap a DoubleFloat into [0, 1) cycles using exact DoubleFloat floor.
[[nodiscard]] DoubleFloat WrapUnitCycles(DoubleFloat cycles) noexcept
{
    const DoubleFloat whole = ComputeFloor(cycles);
    DoubleFloat fractional = SubtractDoubleFloat(cycles, whole);
    if (fractional.High >= 1.0F && fractional.Low >= 0.0F)
    {
        fractional = SubtractDoubleFloat(fractional, 1.0F);
    }
    if (fractional.High < 0.0F || (fractional.High == 0.0F && fractional.Low < 0.0F))
    {
        fractional = AddDoubleFloat(fractional, 1.0F);
    }
    return fractional;
}
} // namespace

DoubleFloat MakeDoubleFloat(float32 high, float32 low) noexcept
{
    if (low == 0.0F)
    {
        return {high, 0.0F};
    }
    return ComputeTwoSum(high, low);
}

DoubleFloat SubtractFloat32Exact(float32 first, float32 second) noexcept
{
    return ComputeTwoSum(first, -second);
}

DoubleFloat AddDoubleFloat(DoubleFloat first, DoubleFloat second) noexcept
{
    // Joldes-Muller-Popescu (2017) Algorithm 6: AccurateDWPlusDW.
    const DoubleFloat sumHigh = ComputeTwoSum(first.High, second.High);
    const DoubleFloat sumLow = ComputeTwoSum(first.Low, second.Low);
    const float32 cross = sumHigh.Low + sumLow.High;
    const DoubleFloat middle = ComputeQuickTwoSum(sumHigh.High, cross);
    const float32 residual = sumLow.Low + middle.Low;
    return ComputeQuickTwoSum(middle.High, residual);
}

DoubleFloat AddDoubleFloat(DoubleFloat first, float32 second) noexcept
{
    // Joldes-Muller-Popescu (2017) Algorithm 4: DWPlusFP.
    const DoubleFloat sum = ComputeTwoSum(first.High, second);
    const float32 residual = first.Low + sum.Low;
    return ComputeQuickTwoSum(sum.High, residual);
}

DoubleFloat SubtractDoubleFloat(DoubleFloat first, DoubleFloat second) noexcept
{
    return AddDoubleFloat(first, NegateDoubleFloat(second));
}

DoubleFloat SubtractDoubleFloat(DoubleFloat first, float32 second) noexcept
{
    return AddDoubleFloat(first, -second);
}

DoubleFloat MultiplyDoubleFloat(DoubleFloat first, DoubleFloat second) noexcept
{
    // Joldes-Muller-Popescu (2017) Algorithm 12: DWTimesDW3.
    const DoubleFloat product = ComputeTwoProduct(first.High, second.High);
    const float32 lowLow = first.Low * second.Low;
    const float32 crossFirst = std::fma(first.High, second.Low, lowLow);
    const float32 crossSecond = std::fma(first.Low, second.High, crossFirst);
    const float32 combinedLow = product.Low + crossSecond;
    return ComputeQuickTwoSum(product.High, combinedLow);
}

DoubleFloat MultiplyDoubleFloat(DoubleFloat first, float32 second) noexcept
{
    // Joldes-Muller-Popescu (2017) Algorithm 8: DWTimesFP1.
    const DoubleFloat product = ComputeTwoProduct(first.High, second);
    const float32 combinedLow = std::fma(first.Low, second, product.Low);
    return ComputeQuickTwoSum(product.High, combinedLow);
}

DoubleFloat DivideDoubleFloat(DoubleFloat numerator, DoubleFloat denominator) noexcept
{
    // Joldes-Muller-Popescu (2017) Algorithm 17: DWDivDW2 with AccurateDWPlusDW residual.
    const float32 quotientHigh = numerator.High / denominator.High;
    const DoubleFloat product = MultiplyDoubleFloat(denominator, quotientHigh);
    const DoubleFloat residual = SubtractDoubleFloat(numerator, product);
    const float32 quotientLow = residual.High / denominator.High;
    return ComputeQuickTwoSum(quotientHigh, quotientLow);
}

DoubleFloat DivideDoubleFloat(DoubleFloat numerator, float32 denominator) noexcept
{
    // Joldes-Muller-Popescu (2017) Algorithm 15: DWDivFP.
    const float32 quotientHigh = numerator.High / denominator;
    const DoubleFloat product = ComputeTwoProduct(quotientHigh, denominator);
    const float32 diffHigh = numerator.High - product.High;
    const float32 diffLow = diffHigh - product.Low;
    const float32 residual = diffLow + numerator.Low;
    const float32 quotientLow = residual / denominator;
    return ComputeQuickTwoSum(quotientHigh, quotientLow);
}

DoubleFloat ComputeDoubleFloatSquareRoot(DoubleFloat value) noexcept
{
    if (value.High == 0.0F && value.Low == 0.0F)
    {
        return {0.0F, 0.0F};
    }
    if (value.High < 0.0F || (value.High == 0.0F && value.Low < 0.0F))
    {
        constexpr float32 QUIET_NAN = std::numeric_limits<float32>::quiet_NaN();
        return {QUIET_NAN, QUIET_NAN};
    }
    const float32 rootHigh = std::sqrt(value.High);
    const DoubleFloat square = ComputeTwoProduct(rootHigh, rootHigh);
    const DoubleFloat residual = SubtractDoubleFloat(value, square);
    const float32 correction = residual.High / (2.0F * rootHigh);
    return ComputeQuickTwoSum(rootHigh, correction);
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters): explicit Cartesian coordinates (first xyz, second xyz).
DoubleFloat ComputeDoubleFloatDistance(float32 firstX,
                                       float32 firstY,
                                       float32 firstZ,
                                       float32 secondX,
                                       float32 secondY,
                                       float32 secondZ) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const DoubleFloat deltaX = SubtractFloat32Exact(secondX, firstX);
    const DoubleFloat deltaY = SubtractFloat32Exact(secondY, firstY);
    const DoubleFloat deltaZ = SubtractFloat32Exact(secondZ, firstZ);
    const DoubleFloat sumXY = AddDoubleFloat(MultiplyDoubleFloat(deltaX, deltaX), MultiplyDoubleFloat(deltaY, deltaY));
    const DoubleFloat squared = AddDoubleFloat(sumXY, MultiplyDoubleFloat(deltaZ, deltaZ));
    return ComputeDoubleFloatSquareRoot(squared);
}

DoubleFloat ComputeDoubleFloatFractionalCycles(DoubleFloat distance, DoubleFloat wavelength) noexcept
{
    return WrapUnitCycles(DivideDoubleFloat(distance, wavelength));
}

Complex32 EvaluateDoubleFloatPhase(DoubleFloat cycles) noexcept
{
    const DoubleFloat unitCycles = WrapUnitCycles(cycles);
    const DoubleFloat quarterScaled = AddDoubleFloat(MultiplyDoubleFloat(unitCycles, QUARTER_CYCLES_PER_TURN), 0.5F);
    const float32 quadrantFloat = std::floor(quarterScaled.High);
    const float32 quadrantAdjust = quadrantFloat == quarterScaled.High ? std::floor(quarterScaled.Low) : 0.0F;
    const float32 roundedQuarter = quadrantFloat + quadrantAdjust;
    const DoubleFloat reducedCycles = SubtractDoubleFloat(unitCycles, roundedQuarter * QUARTER_CYCLE);
    const float32 angle = RoundDoubleFloatToFloat32(MultiplyDoubleFloat(reducedCycles, DOUBLE_FLOAT_TAU));
    const float32 square = angle * angle;
    const float32 cosinePolynomial =
        std::fma(std::fma(std::fma(std::fma(COS_TERM_10, square, COS_TERM_8), square, COS_TERM_6), square, COS_TERM_4),
                 square,
                 COS_TERM_2);
    const float32 cosine = std::fma(cosinePolynomial, square, 1.0F);
    const float32 sinePolynomial =
        std::fma(std::fma(std::fma(std::fma(SIN_TERM_11, square, SIN_TERM_9), square, SIN_TERM_7), square, SIN_TERM_5),
                 square,
                 SIN_TERM_3);
    const float32 sine = std::fma(sinePolynomial * square, angle, angle);
    const uint32 quadrant = static_cast<uint32>(static_cast<int32>(roundedQuarter)) & QUADRANT_MASK;
    switch (quadrant)
    {
        case 0U:
            return {cosine, sine};
        case 1U:
            return {-sine, cosine};
        case 2U:
            return {-cosine, -sine};
        default:
            return {sine, -cosine};
    }
}
} // namespace ludus::foundation::math
