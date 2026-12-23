// Generated from double_float.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Explicit extended-precision scalar: an unevaluated sum (High + Low) of two
// IEEE binary32 values maintained in canonical non-overlapping form
// (|Low| <= 0.5 ulp(High)) via error-free transformations built on fma.
//
// Gives ~48 significant bits (relative unit roundoff u^2 = 2^-48) within the
// binary32 exponent range (full precision for normal operands and results with
// 2^-102 <= |x| <= 2^126). Distinct from float64 and Complex64; never used as
// an implicit stand-in.
//
// Fast-math requirement: error-free transforms require IEEE round-to-nearest
// without reassociation and fused fma. Metal compute and ray passes run with
// MTLMathModeSafe (safe math); Metal raster stages compile with fast math and
// reject DoubleFloat emission.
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
// Taylor coefficients for cos(theta) and sin(theta) on [-pi/4, pi/4].
// Omitted terms: cos theta^12 / 12! < 1.2e-10, sin theta^11 / 11! < 1.8e-9 (< 0.04 float32 ulp).
// Dekker (1971) QuickTwoSum / FastTwoSum. Requires |first| >= |second| (or first == 0).
// Knuth (1998) TwoSum. No ordering assumption; exact when sum does not overflow.
// Hida-Li-Bailey (2001) TwoProduct using correctly rounded FMA.
// Exact floor of a canonical DoubleFloat (handles exact integer High with negative Low).
// Wrap a DoubleFloat into [0, 1) cycles using exact DoubleFloat floor.
#include "complex.slang"
DoubleFloat LudusDoubleFloatInit0(float luslParameter0, float luslParameter1)
{
    DoubleFloat value;
    value.High = luslParameter0;
    value.Low = luslParameter1;
    return value;
}
#line 44 "double_float.lusl"
struct DoubleFloat
{
    float High;
    float Low;
};
#line 51 "double_float.lusl"
static const DoubleFloat DOUBLE_FLOAT_PI = LudusDoubleFloatInit0(PI, -8.742277657347586e-08f);
#line 53 "double_float.lusl"
static const DoubleFloat DOUBLE_FLOAT_TAU = LudusDoubleFloatInit0(TAU, -1.7484555314695172e-07f);
#line 55 "double_float.lusl"
static const DoubleFloat DOUBLE_FLOAT_HALF_PI = LudusDoubleFloatInit0(HALF_PI, -4.371138828673793e-08f);
#line 59 "double_float.lusl"
static const float DOUBLE_FLOAT_COS_TERM_2 = (-1.0f) / 2.0f;
static const float DOUBLE_FLOAT_COS_TERM_4 = 1.0f / 24.0f;
static const float DOUBLE_FLOAT_COS_TERM_6 = (-1.0f) / 720.0f;
static const float DOUBLE_FLOAT_COS_TERM_8 = 1.0f / 40320.0f;
static const float DOUBLE_FLOAT_COS_TERM_10 = (-1.0f) / 3628800.0f;
static const float DOUBLE_FLOAT_SIN_TERM_3 = (-1.0f) / 6.0f;
static const float DOUBLE_FLOAT_SIN_TERM_5 = 1.0f / 120.0f;
static const float DOUBLE_FLOAT_SIN_TERM_7 = (-1.0f) / 5040.0f;
static const float DOUBLE_FLOAT_SIN_TERM_9 = 1.0f / 362880.0f;
static const float DOUBLE_FLOAT_SIN_TERM_11 = (-1.0f) / 39916800.0f;
static const float DOUBLE_FLOAT_QUARTER_CYCLES_PER_TURN = 4.0f;
static const float DOUBLE_FLOAT_QUARTER_CYCLE = 0.25f;
static const uint DOUBLE_FLOAT_QUADRANT_MASK = 3u;
#line 74 "double_float.lusl"
DoubleFloat ComputeDoubleFloatQuickTwoSum(float first, float second)
{
    float sum = first + second;
    float error = second - (sum - first);
    DoubleFloat result = LudusDoubleFloatInit0(sum, error);
    return result;
}
#line 83 "double_float.lusl"
DoubleFloat ComputeDoubleFloatTwoSum(float first, float second)
{
    float sum = first + second;
    float virtualSecond = sum - first;
    float virtualFirst = sum - virtualSecond;
    float errorFirst = first - virtualFirst;
    float errorSecond = second - virtualSecond;
    DoubleFloat result = LudusDoubleFloatInit0(sum, errorFirst + errorSecond);
    return result;
}
#line 95 "double_float.lusl"
DoubleFloat ComputeDoubleFloatTwoProduct(float first, float second)
{
    float product = first * second;
    float error = fma(first, second, -product);
    DoubleFloat result = LudusDoubleFloatInit0(product, error);
    return result;
}
#line 104 "double_float.lusl"
DoubleFloat MakeDoubleFloat(float value)
{
    DoubleFloat result = LudusDoubleFloatInit0(value, 0.0f);
    return result;
}
#line 112 "double_float.lusl"
DoubleFloat MakeDoubleFloat(float high, float low)
{
    if (low == 0.0f)
    {
        DoubleFloat result = LudusDoubleFloatInit0(high, 0.0f);
        return result;
    }
    return ComputeDoubleFloatTwoSum(high, low);
}
#line 123 "double_float.lusl"
DoubleFloat SubtractFloat32Exact(float first, float second)
{
    return ComputeDoubleFloatTwoSum(first, -second);
}
#line 129 "double_float.lusl"
float RoundDoubleFloatToFloat32(DoubleFloat value)
{
    return value.High + value.Low;
}
#line 135 "double_float.lusl"
DoubleFloat NegateDoubleFloat(DoubleFloat value)
{
    DoubleFloat result = LudusDoubleFloatInit0(-value.High, -value.Low);
    return result;
}
#line 142 "double_float.lusl"
DoubleFloat ComputeDoubleFloatAbs(DoubleFloat value)
{
    if ((value.High < 0.0f) || ((value.High == 0.0f) && (value.Low < 0.0f)))
    {
#line 145 "double_float.lusl"
        return NegateDoubleFloat(value);
    }
#line 146 "double_float.lusl"
    return value;
}
#line 151 "double_float.lusl"
DoubleFloat AddDoubleFloat(DoubleFloat first, DoubleFloat second)
{
    DoubleFloat sumHigh = ComputeDoubleFloatTwoSum(first.High, second.High);
    DoubleFloat sumLow = ComputeDoubleFloatTwoSum(first.Low, second.Low);
    float cross = sumHigh.Low + sumLow.High;
    DoubleFloat middle = ComputeDoubleFloatQuickTwoSum(sumHigh.High, cross);
    float residual = sumLow.Low + middle.Low;
    return ComputeDoubleFloatQuickTwoSum(middle.High, residual);
}
#line 163 "double_float.lusl"
DoubleFloat AddDoubleFloat(DoubleFloat first, float second)
{
    DoubleFloat sum = ComputeDoubleFloatTwoSum(first.High, second);
    float residual = first.Low + sum.Low;
    return ComputeDoubleFloatQuickTwoSum(sum.High, residual);
}
#line 171 "double_float.lusl"
DoubleFloat SubtractDoubleFloat(DoubleFloat first, DoubleFloat second)
{
    return AddDoubleFloat(first, NegateDoubleFloat(second));
}
#line 177 "double_float.lusl"
DoubleFloat SubtractDoubleFloat(DoubleFloat first, float second)
{
    return AddDoubleFloat(first, -second);
}
#line 184 "double_float.lusl"
DoubleFloat MultiplyDoubleFloat(DoubleFloat first, DoubleFloat second)
{
    DoubleFloat product = ComputeDoubleFloatTwoProduct(first.High, second.High);
    float lowLow = first.Low * second.Low;
    float crossFirst = fma(first.High, second.Low, lowLow);
    float crossSecond = fma(first.Low, second.High, crossFirst);
    float combinedLow = product.Low + crossSecond;
    return ComputeDoubleFloatQuickTwoSum(product.High, combinedLow);
}
#line 196 "double_float.lusl"
DoubleFloat MultiplyDoubleFloat(DoubleFloat first, float second)
{
    DoubleFloat product = ComputeDoubleFloatTwoProduct(first.High, second);
    float combinedLow = fma(first.Low, second, product.Low);
    return ComputeDoubleFloatQuickTwoSum(product.High, combinedLow);
}
#line 205 "double_float.lusl"
DoubleFloat DivideDoubleFloat(DoubleFloat numerator, DoubleFloat denominator)
{
    float quotientHigh = numerator.High / denominator.High;
    DoubleFloat product = MultiplyDoubleFloat(denominator, quotientHigh);
    DoubleFloat residual = SubtractDoubleFloat(numerator, product);
    float quotientLow = residual.High / denominator.High;
    return ComputeDoubleFloatQuickTwoSum(quotientHigh, quotientLow);
}
#line 216 "double_float.lusl"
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
#line 229 "double_float.lusl"
DoubleFloat ComputeDoubleFloatSquareRoot(DoubleFloat value)
{
    if ((value.High == 0.0f) && (value.Low == 0.0f))
    {
#line 232 "double_float.lusl"
        return MakeDoubleFloat(0.0f);
    }
#line 233 "double_float.lusl"
    if ((value.High < 0.0f) || ((value.High == 0.0f) && (value.Low < 0.0f)))
    {
        float negative = (value.High == 0.0f) ? value.Low : value.High;
        float nanValue = sqrt(negative);
        DoubleFloat nanResult = LudusDoubleFloatInit0(nanValue, nanValue);
        return nanResult;
    }
    float rootHigh = sqrt(value.High);
    DoubleFloat square = ComputeDoubleFloatTwoProduct(rootHigh, rootHigh);
    DoubleFloat residual = SubtractDoubleFloat(value, square);
    float correction = residual.High / (2.0f * rootHigh);
    return ComputeDoubleFloatQuickTwoSum(rootHigh, correction);
}
#line 249 "double_float.lusl"
DoubleFloat ComputeDoubleFloatDistance(float3 first, float3 second)
{
    DoubleFloat deltaX = SubtractFloat32Exact(second.x, first.x);
    DoubleFloat deltaY = SubtractFloat32Exact(second.y, first.y);
    DoubleFloat deltaZ = SubtractFloat32Exact(second.z, first.z);
    DoubleFloat sumXY = AddDoubleFloat(MultiplyDoubleFloat(deltaX, deltaX), MultiplyDoubleFloat(deltaY, deltaY));
    DoubleFloat squared = AddDoubleFloat(sumXY, MultiplyDoubleFloat(deltaZ, deltaZ));
    return ComputeDoubleFloatSquareRoot(squared);
}
#line 260 "double_float.lusl"
DoubleFloat ComputeDoubleFloatFloor(DoubleFloat value)
{
    float floorHigh = floor(value.High);
    float floorLow = 0.0f;
    if (floorHigh == value.High)
    {
#line 265 "double_float.lusl"
        floorLow = floor(value.Low);
    }
#line 266 "double_float.lusl"
    return MakeDoubleFloat(floorHigh, floorLow);
}
#line 270 "double_float.lusl"
DoubleFloat WrapDoubleFloatUnitCycles(DoubleFloat cycles)
{
    DoubleFloat whole = ComputeDoubleFloatFloor(cycles);
    DoubleFloat fractional = SubtractDoubleFloat(cycles, whole);
    if ((fractional.High >= 1.0f) && (fractional.Low >= 0.0f))
    {
#line 275 "double_float.lusl"
        fractional = SubtractDoubleFloat(fractional, 1.0f);
    }
#line 276 "double_float.lusl"
    if ((fractional.High < 0.0f) || ((fractional.High == 0.0f) && (fractional.Low < 0.0f)))
    {
#line 277 "double_float.lusl"
        fractional = AddDoubleFloat(fractional, 1.0f);
    }
#line 278 "double_float.lusl"
    return fractional;
}
#line 283 "double_float.lusl"
DoubleFloat ComputeDoubleFloatFractionalCycles(DoubleFloat distance, DoubleFloat wavelength)
{
    return WrapDoubleFloatUnitCycles(DivideDoubleFloat(distance, wavelength));
}
#line 290 "double_float.lusl"
Complex32 EvaluateDoubleFloatPhase(DoubleFloat cycles)
{
    DoubleFloat unitCycles = WrapDoubleFloatUnitCycles(cycles);
    DoubleFloat quarterScaled = AddDoubleFloat(MultiplyDoubleFloat(unitCycles, DOUBLE_FLOAT_QUARTER_CYCLES_PER_TURN), 0.5f);
#line 295 "double_float.lusl"
    float quadrantFloat = floor(quarterScaled.High);
    float quadrantAdjust = (quadrantFloat == quarterScaled.High) ? floor(quarterScaled.Low) : 0.0f;
    float roundedQuarter = quadrantFloat + quadrantAdjust;
    DoubleFloat reducedCycles = SubtractDoubleFloat(unitCycles, roundedQuarter * DOUBLE_FLOAT_QUARTER_CYCLE);
    float angle = RoundDoubleFloatToFloat32(MultiplyDoubleFloat(reducedCycles, DOUBLE_FLOAT_TAU));
    float square = angle * angle;
    float cosinePolynomial = fma(fma(fma(fma(DOUBLE_FLOAT_COS_TERM_10, square, DOUBLE_FLOAT_COS_TERM_8), square, DOUBLE_FLOAT_COS_TERM_6), square, DOUBLE_FLOAT_COS_TERM_4), square, DOUBLE_FLOAT_COS_TERM_2);
#line 307 "double_float.lusl"
    float cosine = fma(cosinePolynomial, square, 1.0f);
    float sinePolynomial = fma(fma(fma(fma(DOUBLE_FLOAT_SIN_TERM_11, square, DOUBLE_FLOAT_SIN_TERM_9), square, DOUBLE_FLOAT_SIN_TERM_7), square, DOUBLE_FLOAT_SIN_TERM_5), square, DOUBLE_FLOAT_SIN_TERM_3);
#line 314 "double_float.lusl"
    float sine = fma(sinePolynomial * square, angle, angle);
    uint quadrant = uint(int(roundedQuarter)) & DOUBLE_FLOAT_QUADRANT_MASK;
    if (quadrant == 0u)
    {
#line 317 "double_float.lusl"
        return MakeComplex32(cosine, sine);
    }
#line 318 "double_float.lusl"
    if (quadrant == 1u)
    {
#line 319 "double_float.lusl"
        return MakeComplex32(-sine, cosine);
    }
#line 320 "double_float.lusl"
    if (quadrant == 2u)
    {
#line 321 "double_float.lusl"
        return MakeComplex32(-cosine, -sine);
    }
#line 322 "double_float.lusl"
    return MakeComplex32(sine, -cosine);
}
#line 326 "double_float.lusl"
bool IsDoubleFloatEqual(DoubleFloat first, DoubleFloat second)
{
    return (first.High == second.High) && (first.Low == second.Low);
}
#line 332 "double_float.lusl"
bool IsDoubleFloatLess(DoubleFloat first, DoubleFloat second)
{
    return (first.High < second.High) || ((first.High == second.High) && (first.Low < second.Low));
}
#line 338 "double_float.lusl"
bool IsDoubleFloatLessOrEqual(DoubleFloat first, DoubleFloat second)
{
    return (first.High < second.High) || ((first.High == second.High) && (first.Low <= second.Low));
}
#line 344 "double_float.lusl"
bool IsDoubleFloatGreater(DoubleFloat first, DoubleFloat second)
{
    return IsDoubleFloatLess(second, first);
}
#line 350 "double_float.lusl"
bool IsDoubleFloatGreaterOrEqual(DoubleFloat first, DoubleFloat second)
{
    return IsDoubleFloatLessOrEqual(second, first);
}
#line 356 "double_float.lusl"
int CompareDoubleFloat(DoubleFloat first, DoubleFloat second)
{
    if (IsDoubleFloatLess(first, second) == true)
    {
#line 359 "double_float.lusl"
        return (-1);
    }
#line 360 "double_float.lusl"
    if (IsDoubleFloatGreater(first, second) == true)
    {
#line 361 "double_float.lusl"
        return 1;
    }
#line 362 "double_float.lusl"
    return 0;
}
// clang-format on
