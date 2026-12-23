#pragma once
#include "complex.slang"

// Explicit extended-precision scalar: an unevaluated sum (High + Low) of two
// IEEE binary32 values maintained in canonical non-overlapping form
// (|Low| <= 0.5 ulp(High)) via error-free transformations.
//
// Gives ~48 significant bits (relative unit roundoff u^2 = 2^-48) within the
// binary32 exponent range (full precision for normal operands and results with
// 2^-102 <= |x| <= 2^126). Distinct from float64 and Complex64; never used as
// an implicit stand-in.
//
// Fast-math requirement: error-free transforms require IEEE round-to-nearest
// without reassociation. No result relies on a fused fma, except on Metal, which
// guarantees one. Metal compute and ray passes run with MTLMathModeSafe (safe
// math); Metal raster stages compile with fast math and reject DoubleFloat
// emission.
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

/// Unevaluated sum High + Low of two IEEE binary32 values (~48 significant bits).
/// Operations assume canonical form (|Low| <= 0.5 ulp(High)); construct via MakeDoubleFloat.
struct DoubleFloat
{
    float High;
    float Low;
};

/// Pi split into two IEEE binary32 parts (residual error 3.43e-15).
static const DoubleFloat DOUBLE_FLOAT_PI = {0x1.921fb6p+1f, -0x1.777a5cp-24f};
/// Full turn (2 * pi) split into two IEEE binary32 parts (residual error 6.86e-15).
static const DoubleFloat DOUBLE_FLOAT_TAU = {0x1.921fb6p+2f, -0x1.777a5cp-23f};
/// Quarter turn (pi / 2) split into two IEEE binary32 parts (residual error 1.72e-15).
static const DoubleFloat DOUBLE_FLOAT_HALF_PI = {0x1.921fb6p+0f, -0x1.777a5cp-25f};

// Taylor coefficients for cos(theta) and sin(theta) on [-pi/4, pi/4].
// Omitted terms: cos theta^12 / 12! < 1.2e-10, sin theta^11 / 11! < 1.8e-9 (< 0.04 float32 ulp).
static const float DOUBLE_FLOAT_COS_TERM_2 = -1.0f / 2.0f;
static const float DOUBLE_FLOAT_COS_TERM_4 = 1.0f / 24.0f;
static const float DOUBLE_FLOAT_COS_TERM_6 = -1.0f / 720.0f;
static const float DOUBLE_FLOAT_COS_TERM_8 = 1.0f / 40320.0f;
static const float DOUBLE_FLOAT_COS_TERM_10 = -1.0f / 3628800.0f;
static const float DOUBLE_FLOAT_SIN_TERM_3 = -1.0f / 6.0f;
static const float DOUBLE_FLOAT_SIN_TERM_5 = 1.0f / 120.0f;
static const float DOUBLE_FLOAT_SIN_TERM_7 = -1.0f / 5040.0f;
static const float DOUBLE_FLOAT_SIN_TERM_9 = 1.0f / 362880.0f;
static const float DOUBLE_FLOAT_SIN_TERM_11 = -1.0f / 39916800.0f;
static const float DOUBLE_FLOAT_QUARTER_CYCLES_PER_TURN = 4.0f;
static const float DOUBLE_FLOAT_QUARTER_CYCLE = 0.25f;
static const uint DOUBLE_FLOAT_QUADRANT_MASK = 3u;
// Keeps the leading 12 significant bits of a normal binary32 value; the remainder also has at most 12.
static const uint DOUBLE_FLOAT_LEADING_HALF_MASK = 0xfffff000u;

// Dekker (1971) QuickTwoSum / FastTwoSum. Requires |first| >= |second| (or first == 0).
DoubleFloat ComputeDoubleFloatQuickTwoSum(float first, float second)
{
    float sum = first + second;
    float error = second - (sum - first);
    DoubleFloat result = {sum, error};
    return result;
}

// Knuth (1998) TwoSum. No ordering assumption; exact when sum does not overflow.
DoubleFloat ComputeDoubleFloatTwoSum(float first, float second)
{
    float sum = first + second;
    float virtualSecond = sum - first;
    float virtualFirst = sum - virtualSecond;
    float errorFirst = first - virtualFirst;
    float errorSecond = second - virtualSecond;
    DoubleFloat result = {sum, errorFirst + errorSecond};
    return result;
}

// Rounding error of product, the rounded first * second. Metal fuses fma. WGSL, HLSL mad and SPIR-V Fma may round the
// product first, which returns 0 here, so other targets use Dekker's (1971) product. Splitting the bits instead of
// multiplying by 2^12 + 1 cannot overflow, and every partial product is exact, so fusing one changes nothing.
static float ComputeDoubleFloatProductError(float first, float second, float product)
{
    __target_switch
    {
        case metal:
            return fma(first, second, -product);
        default:
            float firstHigh = asfloat(asuint(first) & DOUBLE_FLOAT_LEADING_HALF_MASK);
            float firstLow = first - firstHigh;
            float secondHigh = asfloat(asuint(second) & DOUBLE_FLOAT_LEADING_HALF_MASK);
            float secondLow = second - secondHigh;
            float error = firstHigh * secondHigh - product;
            error += firstHigh * secondLow;
            error += firstLow * secondHigh;
            error += firstLow * secondLow;
            return error;
    }
}

// TwoProduct (Dekker 1971; Hida-Li-Bailey 2001 for the FMA form).
DoubleFloat ComputeDoubleFloatTwoProduct(float first, float second)
{
    float product = first * second;
    DoubleFloat result = {product, ComputeDoubleFloatProductError(first, second, product)};
    return result;
}

/// Exact conversion from a single binary32 value (error 0).
DoubleFloat MakeDoubleFloat(float value)
{
    DoubleFloat result = {value, 0.0f};
    return result;
}

/// Construct a canonical DoubleFloat from two binary32 parts using Knuth's TwoSum.
/// Exact when high + low does not overflow binary32; if low is zero, returns {high, 0} unchanged.
DoubleFloat MakeDoubleFloat(float high, float low)
{
    if (low == 0.0f)
    {
        DoubleFloat result = {high, 0.0f};
        return result;
    }
    return ComputeDoubleFloatTwoSum(high, low);
}

/// Exact difference of two binary32 values using Knuth's TwoSum (error 0 when finite and no overflow).
DoubleFloat SubtractFloat32Exact(float first, float second)
{
    return ComputeDoubleFloatTwoSum(first, -second);
}

/// Round a DoubleFloat to a single binary32 value (High + Low).
float RoundDoubleFloatToFloat32(DoubleFloat value)
{
    return value.High + value.Low;
}

/// Exact additive inverse.
DoubleFloat NegateDoubleFloat(DoubleFloat value)
{
    DoubleFloat result = {-value.High, -value.Low};
    return result;
}

/// Exact magnitude for canonical values.
DoubleFloat ComputeDoubleFloatAbs(DoubleFloat value)
{
    if (value.High < 0.0f || (value.High == 0.0f && value.Low < 0.0f))
        return NegateDoubleFloat(value);
    return value;
}

/// Sum of two DoubleFloat values (Joldes-Muller-Popescu Algorithm 6, AccurateDWPlusDW).
/// Relative error <= 3 u^2 + 13 u^3 (~3 ulps of DoubleFloat).
DoubleFloat AddDoubleFloat(DoubleFloat first, DoubleFloat second)
{
    DoubleFloat sumHigh = ComputeDoubleFloatTwoSum(first.High, second.High);
    DoubleFloat sumLow = ComputeDoubleFloatTwoSum(first.Low, second.Low);
    float cross = sumHigh.Low + sumLow.High;
    DoubleFloat middle = ComputeDoubleFloatQuickTwoSum(sumHigh.High, cross);
    float residual = sumLow.Low + middle.Low;
    return ComputeDoubleFloatQuickTwoSum(middle.High, residual);
}

/// Sum of a DoubleFloat and a binary32 value (Joldes-Muller-Popescu Algorithm 4, DWPlusFP).
/// Relative error <= 2 u^2 (~2 ulps of DoubleFloat).
DoubleFloat AddDoubleFloat(DoubleFloat first, float second)
{
    DoubleFloat sum = ComputeDoubleFloatTwoSum(first.High, second);
    float residual = first.Low + sum.Low;
    return ComputeDoubleFloatQuickTwoSum(sum.High, residual);
}

/// Difference of two DoubleFloat values (AccurateDWPlusDW with negated second operand).
DoubleFloat SubtractDoubleFloat(DoubleFloat first, DoubleFloat second)
{
    return AddDoubleFloat(first, NegateDoubleFloat(second));
}

/// Difference of a DoubleFloat and a binary32 value (DWPlusFP with negated second operand).
DoubleFloat SubtractDoubleFloat(DoubleFloat first, float second)
{
    return AddDoubleFloat(first, -second);
}

/// Product of two DoubleFloat values using FMA (Joldes-Muller-Popescu Algorithm 12, DWTimesDW3).
/// Relative error <= 4 u^2 (~4 ulps of DoubleFloat).
DoubleFloat MultiplyDoubleFloat(DoubleFloat first, DoubleFloat second)
{
    DoubleFloat product = ComputeDoubleFloatTwoProduct(first.High, second.High);
    float lowLow = first.Low * second.Low;
    float crossFirst = fma(first.High, second.Low, lowLow);
    float crossSecond = fma(first.Low, second.High, crossFirst);
    float combinedLow = product.Low + crossSecond;
    return ComputeDoubleFloatQuickTwoSum(product.High, combinedLow);
}

/// Product of a DoubleFloat and a binary32 value using FMA (Joldes-Muller-Popescu Algorithm 8, DWTimesFP1).
/// Relative error <= 2 u^2 (~2 ulps of DoubleFloat).
DoubleFloat MultiplyDoubleFloat(DoubleFloat first, float second)
{
    DoubleFloat product = ComputeDoubleFloatTwoProduct(first.High, second);
    float combinedLow = fma(first.Low, second, product.Low);
    return ComputeDoubleFloatQuickTwoSum(product.High, combinedLow);
}

/// Quotient of two DoubleFloat values using FMA (Joldes-Muller-Popescu Algorithm 17, DWDivDW2 with exact residual).
/// Requires nonzero denominator; relative error <= 10 u^2 (~10 ulps of DoubleFloat) for normal finite operands.
DoubleFloat DivideDoubleFloat(DoubleFloat numerator, DoubleFloat denominator)
{
    float quotientHigh = numerator.High / denominator.High;
    DoubleFloat product = MultiplyDoubleFloat(denominator, quotientHigh);
    DoubleFloat residual = SubtractDoubleFloat(numerator, product);
    float quotientLow = residual.High / denominator.High;
    return ComputeDoubleFloatQuickTwoSum(quotientHigh, quotientLow);
}

/// Quotient of a DoubleFloat and a binary32 value using FMA (Joldes-Muller-Popescu Algorithm 15, DWDivFP).
/// Requires nonzero denominator; relative error <= 3 u^2 (~3 ulps of DoubleFloat) for normal finite operands.
DoubleFloat DivideDoubleFloat(DoubleFloat numerator, float denominator)
{
    float quotientHigh = numerator.High / denominator;
    DoubleFloat product = ComputeDoubleFloatTwoProduct(quotientHigh, denominator);
    float diffHigh = numerator.High - product.High;
    float diffLow = diffHigh - product.Low;
    float residual = diffLow + numerator.Low;
    float quotientLow = residual / denominator;
    return ComputeDoubleFloatQuickTwoSum(quotientHigh, quotientLow);
}

/// Principal square root of a nonnegative DoubleFloat (one Newton refinement from binary32 sqrt).
/// Returns {0, 0} for zero and NaN for negative inputs.
DoubleFloat ComputeDoubleFloatSquareRoot(DoubleFloat value)
{
    if (value.High == 0.0f && value.Low == 0.0f)
        return MakeDoubleFloat(0.0f);
    if (value.High < 0.0f || (value.High == 0.0f && value.Low < 0.0f))
    {
        float negative = value.High == 0.0f ? value.Low : value.High;
        float nanValue = sqrt(negative);
        DoubleFloat nanResult = {nanValue, nanValue};
        return nanResult;
    }
    float rootHigh = sqrt(value.High);
    DoubleFloat square = ComputeDoubleFloatTwoProduct(rootHigh, rootHigh);
    DoubleFloat residual = SubtractDoubleFloat(value, square);
    float correction = residual.High / (2.0f * rootHigh);
    return ComputeDoubleFloatQuickTwoSum(rootHigh, correction);
}

/// Euclidean distance between two binary32 3D positions computed in DoubleFloat.
/// Intermediate squared components must fit in binary32 finite range without overflowing.
DoubleFloat ComputeDoubleFloatDistance(float3 first, float3 second)
{
    DoubleFloat deltaX = SubtractFloat32Exact(second.x, first.x);
    DoubleFloat deltaY = SubtractFloat32Exact(second.y, first.y);
    DoubleFloat deltaZ = SubtractFloat32Exact(second.z, first.z);
    DoubleFloat sumXY = AddDoubleFloat(MultiplyDoubleFloat(deltaX, deltaX), MultiplyDoubleFloat(deltaY, deltaY));
    DoubleFloat squared = AddDoubleFloat(sumXY, MultiplyDoubleFloat(deltaZ, deltaZ));
    return ComputeDoubleFloatSquareRoot(squared);
}

// Exact floor of a canonical DoubleFloat (handles exact integer High with negative Low).
DoubleFloat ComputeDoubleFloatFloor(DoubleFloat value)
{
    float floorHigh = floor(value.High);
    float floorLow = 0.0f;
    if (floorHigh == value.High)
        floorLow = floor(value.Low);
    return MakeDoubleFloat(floorHigh, floorLow);
}

// Wrap a DoubleFloat into [0, 1) cycles using exact DoubleFloat floor.
DoubleFloat WrapDoubleFloatUnitCycles(DoubleFloat cycles)
{
    DoubleFloat whole = ComputeDoubleFloatFloor(cycles);
    DoubleFloat fractional = SubtractDoubleFloat(cycles, whole);
    if (fractional.High >= 1.0f && fractional.Low >= 0.0f)
        fractional = SubtractDoubleFloat(fractional, 1.0f);
    if (fractional.High < 0.0f || (fractional.High == 0.0f && fractional.Low < 0.0f))
        fractional = AddDoubleFloat(fractional, 1.0f);
    return fractional;
}

/// Fractional cycles of distance / wavelength in [0, 1).
/// Preserves ~(48 - log2(distance / wavelength)) fractional bits for positive finite inputs below 2^48 cycles.
DoubleFloat ComputeDoubleFloatFractionalCycles(DoubleFloat distance, DoubleFloat wavelength)
{
    return WrapDoubleFloatUnitCycles(DivideDoubleFloat(distance, wavelength));
}

/// Unit phasor exp(+i * 2 * pi * cycles) = (cos, sin) as Complex32.
/// Reduces cycles to [-0.125, 0.125] before multiplying by DoubleFloat tau, avoiding cancellation near cardinal angles.
Complex32 EvaluateDoubleFloatPhase(DoubleFloat cycles)
{
    DoubleFloat unitCycles = WrapDoubleFloatUnitCycles(cycles);
    DoubleFloat quarterScaled =
        AddDoubleFloat(MultiplyDoubleFloat(unitCycles, DOUBLE_FLOAT_QUARTER_CYCLES_PER_TURN), 0.5f);
    float quadrantFloat = floor(quarterScaled.High);
    float quadrantAdjust = quadrantFloat == quarterScaled.High ? floor(quarterScaled.Low) : 0.0f;
    float roundedQuarter = quadrantFloat + quadrantAdjust;
    DoubleFloat reducedCycles = SubtractDoubleFloat(unitCycles, roundedQuarter * DOUBLE_FLOAT_QUARTER_CYCLE);
    float angle = RoundDoubleFloatToFloat32(MultiplyDoubleFloat(reducedCycles, DOUBLE_FLOAT_TAU));
    float square = angle * angle;
    float cosinePolynomial =
        fma(fma(fma(fma(DOUBLE_FLOAT_COS_TERM_10, square, DOUBLE_FLOAT_COS_TERM_8), square, DOUBLE_FLOAT_COS_TERM_6),
                square,
                DOUBLE_FLOAT_COS_TERM_4),
            square,
            DOUBLE_FLOAT_COS_TERM_2);
    float cosine = fma(cosinePolynomial, square, 1.0f);
    float sinePolynomial =
        fma(fma(fma(fma(DOUBLE_FLOAT_SIN_TERM_11, square, DOUBLE_FLOAT_SIN_TERM_9), square, DOUBLE_FLOAT_SIN_TERM_7),
                square,
                DOUBLE_FLOAT_SIN_TERM_5),
            square,
            DOUBLE_FLOAT_SIN_TERM_3);
    float sine = fma(sinePolynomial * square, angle, angle);
    uint quadrant = uint(int(roundedQuarter)) & DOUBLE_FLOAT_QUADRANT_MASK;
    if (quadrant == 0u)
        return MakeComplex32(cosine, sine);
    if (quadrant == 1u)
        return MakeComplex32(-sine, cosine);
    if (quadrant == 2u)
        return MakeComplex32(-cosine, -sine);
    return MakeComplex32(sine, -cosine);
}

/// True when two canonical DoubleFloat values are numerically equal (IEEE semantics: -0 == +0, NaN is false).
bool IsDoubleFloatEqual(DoubleFloat first, DoubleFloat second)
{
    return first.High == second.High && first.Low == second.Low;
}

/// True when canonical first < second (false if either operand is NaN).
bool IsDoubleFloatLess(DoubleFloat first, DoubleFloat second)
{
    return first.High < second.High || (first.High == second.High && first.Low < second.Low);
}

/// True when canonical first <= second (false if either operand is NaN).
bool IsDoubleFloatLessOrEqual(DoubleFloat first, DoubleFloat second)
{
    return first.High < second.High || (first.High == second.High && first.Low <= second.Low);
}

/// True when canonical first > second (false if either operand is NaN).
bool IsDoubleFloatGreater(DoubleFloat first, DoubleFloat second)
{
    return IsDoubleFloatLess(second, first);
}

/// True when canonical first >= second (false if either operand is NaN).
bool IsDoubleFloatGreaterOrEqual(DoubleFloat first, DoubleFloat second)
{
    return IsDoubleFloatLessOrEqual(second, first);
}

/// Three-way comparison of canonical DoubleFloat values: -1 (less), 0 (equal or unordered NaN), 1 (greater).
int CompareDoubleFloat(DoubleFloat first, DoubleFloat second)
{
    if (IsDoubleFloatLess(first, second) == true)
        return -1;
    if (IsDoubleFloatGreater(first, second) == true)
        return 1;
    return 0;
}
