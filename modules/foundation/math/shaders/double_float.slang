// Generated from double_float.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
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
// without reassociation. Only native Metal relies on a fused fma. Metal compute
// and ray passes use MTLMathModeSafe. Metal raster stages compile with fast math
// and reject DoubleFloat emission.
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
// Keep the leading 12 significant bits. The remainder also has at most 12.
// WGSL, HLSL mad and SPIR-V Fma may round the product before subtraction.
// Dekker's split uses bits to avoid overflow and makes each partial product exact.
// TwoProduct (Dekker 1971, Hida-Li-Bailey 2001 for the FMA form).
// Exact floor of a canonical DoubleFloat (handles exact integer High with negative Low).
// Wrap a DoubleFloat into [0, 1) cycles using exact DoubleFloat floor.
#include "complex.slang"

// Only native Metal guarantees a fused result. SPIR-V translated to Metal still uses the split product.
static bool HasDoubleFloatFusedProduct()
{
    __target_switch
    {
        case metal:
            return true;
        default:
            return false;
    }
}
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
#line 100 "double_float.lusl"
static const uint DOUBLE_FLOAT_LEADING_HALF_MASK = 4294963200u;
#line 104 "double_float.lusl"
float ComputeDoubleFloatProductError(float first, float second, float product)
{
    if (HasDoubleFloatFusedProduct() == true)
    {
#line 107 "double_float.lusl"
        return fma(first, second, -product);
    }
#line 108 "double_float.lusl"
    float firstHigh = asfloat(asuint(first) & DOUBLE_FLOAT_LEADING_HALF_MASK);
    float firstLow = first - firstHigh;
    float secondHigh = asfloat(asuint(second) & DOUBLE_FLOAT_LEADING_HALF_MASK);
    float secondLow = second - secondHigh;
    float error = (firstHigh * secondHigh) - product;
    error += firstHigh * secondLow;
    error += firstLow * secondHigh;
    error += firstLow * secondLow;
    return error;
}
#line 120 "double_float.lusl"
DoubleFloat ComputeDoubleFloatTwoProduct(float first, float second)
{
    float product = first * second;
    float error = ComputeDoubleFloatProductError(first, second, product);
    DoubleFloat result = LudusDoubleFloatInit0(product, error);
    return result;
}
#line 129 "double_float.lusl"
DoubleFloat MakeDoubleFloat(float value)
{
    DoubleFloat result = LudusDoubleFloatInit0(value, 0.0f);
    return result;
}
#line 137 "double_float.lusl"
DoubleFloat MakeDoubleFloat(float high, float low)
{
    if (low == 0.0f)
    {
        DoubleFloat result = LudusDoubleFloatInit0(high, 0.0f);
        return result;
    }
    return ComputeDoubleFloatTwoSum(high, low);
}
#line 148 "double_float.lusl"
DoubleFloat SubtractFloat32Exact(float first, float second)
{
    return ComputeDoubleFloatTwoSum(first, -second);
}
#line 154 "double_float.lusl"
float RoundDoubleFloatToFloat32(DoubleFloat value)
{
    return value.High + value.Low;
}
#line 160 "double_float.lusl"
DoubleFloat NegateDoubleFloat(DoubleFloat value)
{
    DoubleFloat result = LudusDoubleFloatInit0(-value.High, -value.Low);
    return result;
}
#line 167 "double_float.lusl"
DoubleFloat ComputeDoubleFloatAbs(DoubleFloat value)
{
    if ((value.High < 0.0f) || ((value.High == 0.0f) && (value.Low < 0.0f)))
    {
#line 170 "double_float.lusl"
        return NegateDoubleFloat(value);
    }
#line 171 "double_float.lusl"
    return value;
}
#line 176 "double_float.lusl"
DoubleFloat AddDoubleFloat(DoubleFloat first, DoubleFloat second)
{
    DoubleFloat sumHigh = ComputeDoubleFloatTwoSum(first.High, second.High);
    DoubleFloat sumLow = ComputeDoubleFloatTwoSum(first.Low, second.Low);
    float cross = sumHigh.Low + sumLow.High;
    DoubleFloat middle = ComputeDoubleFloatQuickTwoSum(sumHigh.High, cross);
    float residual = sumLow.Low + middle.Low;
    return ComputeDoubleFloatQuickTwoSum(middle.High, residual);
}
#line 188 "double_float.lusl"
DoubleFloat AddDoubleFloat(DoubleFloat first, float second)
{
    DoubleFloat sum = ComputeDoubleFloatTwoSum(first.High, second);
    float residual = first.Low + sum.Low;
    return ComputeDoubleFloatQuickTwoSum(sum.High, residual);
}
#line 196 "double_float.lusl"
DoubleFloat SubtractDoubleFloat(DoubleFloat first, DoubleFloat second)
{
    return AddDoubleFloat(first, NegateDoubleFloat(second));
}
#line 202 "double_float.lusl"
DoubleFloat SubtractDoubleFloat(DoubleFloat first, float second)
{
    return AddDoubleFloat(first, -second);
}
#line 209 "double_float.lusl"
DoubleFloat MultiplyDoubleFloat(DoubleFloat first, DoubleFloat second)
{
    DoubleFloat product = ComputeDoubleFloatTwoProduct(first.High, second.High);
    float lowLow = first.Low * second.Low;
    float crossFirst = fma(first.High, second.Low, lowLow);
    float crossSecond = fma(first.Low, second.High, crossFirst);
    float combinedLow = product.Low + crossSecond;
    return ComputeDoubleFloatQuickTwoSum(product.High, combinedLow);
}
#line 221 "double_float.lusl"
DoubleFloat MultiplyDoubleFloat(DoubleFloat first, float second)
{
    DoubleFloat product = ComputeDoubleFloatTwoProduct(first.High, second);
    float combinedLow = fma(first.Low, second, product.Low);
    return ComputeDoubleFloatQuickTwoSum(product.High, combinedLow);
}
#line 230 "double_float.lusl"
DoubleFloat DivideDoubleFloat(DoubleFloat numerator, DoubleFloat denominator)
{
    float quotientHigh = numerator.High / denominator.High;
    DoubleFloat product = MultiplyDoubleFloat(denominator, quotientHigh);
    DoubleFloat residual = SubtractDoubleFloat(numerator, product);
    float quotientLow = residual.High / denominator.High;
    return ComputeDoubleFloatQuickTwoSum(quotientHigh, quotientLow);
}
#line 241 "double_float.lusl"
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
#line 254 "double_float.lusl"
DoubleFloat ComputeDoubleFloatSquareRoot(DoubleFloat value)
{
    if ((value.High == 0.0f) && (value.Low == 0.0f))
    {
#line 257 "double_float.lusl"
        return MakeDoubleFloat(0.0f);
    }
#line 258 "double_float.lusl"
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
#line 274 "double_float.lusl"
DoubleFloat ComputeDoubleFloatDistance(float3 first, float3 second)
{
    DoubleFloat deltaX = SubtractFloat32Exact(second.x, first.x);
    DoubleFloat deltaY = SubtractFloat32Exact(second.y, first.y);
    DoubleFloat deltaZ = SubtractFloat32Exact(second.z, first.z);
    DoubleFloat sumXY = AddDoubleFloat(MultiplyDoubleFloat(deltaX, deltaX), MultiplyDoubleFloat(deltaY, deltaY));
    DoubleFloat squared = AddDoubleFloat(sumXY, MultiplyDoubleFloat(deltaZ, deltaZ));
    return ComputeDoubleFloatSquareRoot(squared);
}
#line 285 "double_float.lusl"
DoubleFloat ComputeDoubleFloatFloor(DoubleFloat value)
{
    float floorHigh = floor(value.High);
    float floorLow = 0.0f;
    if (floorHigh == value.High)
    {
#line 290 "double_float.lusl"
        floorLow = floor(value.Low);
    }
#line 291 "double_float.lusl"
    return MakeDoubleFloat(floorHigh, floorLow);
}
#line 295 "double_float.lusl"
DoubleFloat WrapDoubleFloatUnitCycles(DoubleFloat cycles)
{
    DoubleFloat whole = ComputeDoubleFloatFloor(cycles);
    DoubleFloat fractional = SubtractDoubleFloat(cycles, whole);
    if ((fractional.High >= 1.0f) && (fractional.Low >= 0.0f))
    {
#line 300 "double_float.lusl"
        fractional = SubtractDoubleFloat(fractional, 1.0f);
    }
#line 301 "double_float.lusl"
    if ((fractional.High < 0.0f) || ((fractional.High == 0.0f) && (fractional.Low < 0.0f)))
    {
#line 302 "double_float.lusl"
        fractional = AddDoubleFloat(fractional, 1.0f);
    }
#line 303 "double_float.lusl"
    return fractional;
}
#line 308 "double_float.lusl"
DoubleFloat ComputeDoubleFloatFractionalCycles(DoubleFloat distance, DoubleFloat wavelength)
{
    return WrapDoubleFloatUnitCycles(DivideDoubleFloat(distance, wavelength));
}
#line 315 "double_float.lusl"
Complex32 EvaluateDoubleFloatPhase(DoubleFloat cycles)
{
    DoubleFloat unitCycles = WrapDoubleFloatUnitCycles(cycles);
    DoubleFloat quarterScaled = AddDoubleFloat(MultiplyDoubleFloat(unitCycles, DOUBLE_FLOAT_QUARTER_CYCLES_PER_TURN), 0.5f);
#line 320 "double_float.lusl"
    float quadrantFloat = floor(quarterScaled.High);
    float quadrantAdjust = (quadrantFloat == quarterScaled.High) ? floor(quarterScaled.Low) : 0.0f;
    float roundedQuarter = quadrantFloat + quadrantAdjust;
    DoubleFloat reducedCycles = SubtractDoubleFloat(unitCycles, roundedQuarter * DOUBLE_FLOAT_QUARTER_CYCLE);
    float angle = RoundDoubleFloatToFloat32(MultiplyDoubleFloat(reducedCycles, DOUBLE_FLOAT_TAU));
    float square = angle * angle;
    float cosinePolynomial = fma(fma(fma(fma(DOUBLE_FLOAT_COS_TERM_10, square, DOUBLE_FLOAT_COS_TERM_8), square, DOUBLE_FLOAT_COS_TERM_6), square, DOUBLE_FLOAT_COS_TERM_4), square, DOUBLE_FLOAT_COS_TERM_2);
#line 332 "double_float.lusl"
    float cosine = fma(cosinePolynomial, square, 1.0f);
    float sinePolynomial = fma(fma(fma(fma(DOUBLE_FLOAT_SIN_TERM_11, square, DOUBLE_FLOAT_SIN_TERM_9), square, DOUBLE_FLOAT_SIN_TERM_7), square, DOUBLE_FLOAT_SIN_TERM_5), square, DOUBLE_FLOAT_SIN_TERM_3);
#line 339 "double_float.lusl"
    float sine = fma(sinePolynomial * square, angle, angle);
    uint quadrant = uint(int(roundedQuarter)) & DOUBLE_FLOAT_QUADRANT_MASK;
    if (quadrant == 0u)
    {
#line 342 "double_float.lusl"
        return MakeComplex32(cosine, sine);
    }
#line 343 "double_float.lusl"
    if (quadrant == 1u)
    {
#line 344 "double_float.lusl"
        return MakeComplex32(-sine, cosine);
    }
#line 345 "double_float.lusl"
    if (quadrant == 2u)
    {
#line 346 "double_float.lusl"
        return MakeComplex32(-cosine, -sine);
    }
#line 347 "double_float.lusl"
    return MakeComplex32(sine, -cosine);
}
#line 351 "double_float.lusl"
bool IsDoubleFloatEqual(DoubleFloat first, DoubleFloat second)
{
    return (first.High == second.High) && (first.Low == second.Low);
}
#line 357 "double_float.lusl"
bool IsDoubleFloatLess(DoubleFloat first, DoubleFloat second)
{
    return (first.High < second.High) || ((first.High == second.High) && (first.Low < second.Low));
}
#line 363 "double_float.lusl"
bool IsDoubleFloatLessOrEqual(DoubleFloat first, DoubleFloat second)
{
    return (first.High < second.High) || ((first.High == second.High) && (first.Low <= second.Low));
}
#line 369 "double_float.lusl"
bool IsDoubleFloatGreater(DoubleFloat first, DoubleFloat second)
{
    return IsDoubleFloatLess(second, first);
}
#line 375 "double_float.lusl"
bool IsDoubleFloatGreaterOrEqual(DoubleFloat first, DoubleFloat second)
{
    return IsDoubleFloatLessOrEqual(second, first);
}
#line 381 "double_float.lusl"
int CompareDoubleFloat(DoubleFloat first, DoubleFloat second)
{
    if (IsDoubleFloatLess(first, second) == true)
    {
#line 384 "double_float.lusl"
        return (-1);
    }
#line 385 "double_float.lusl"
    if (IsDoubleFloatGreater(first, second) == true)
    {
#line 386 "double_float.lusl"
        return 1;
    }
#line 387 "double_float.lusl"
    return 0;
}
// clang-format on
