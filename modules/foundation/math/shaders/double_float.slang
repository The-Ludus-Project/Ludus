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
// Compilers may simplify ordinary operations. These two keep the rounding that error-free transformations recover.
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

// A compiler may simplify (a + b) - a to b, which makes every rounding error 0; Mesa does for SPIR-V without
// NoContraction. Slang 2026.1.2 ignores precise for SPIR-V, so decorate the instruction. It also copies precise into
// Metal and WGSL, where the word is invalid. Metal compute uses safe math, and WGSL keeps the operations as written.
// clang-format off: it breaks the operand and result names in SPIR-V assembly.

// Rounded sum that compilers must evaluate as written.
static float ComputeDoubleFloatRoundedSum(float first, float second)
{
    __target_switch
    {
        case spirv:
            return spirv_asm
            {
                %exact:$$float = OpFAdd $first $second;
                OpDecorate %exact NoContraction;
                result:$$float = OpCopyObject %exact
            };
        case hlsl:
            precise float exact = first + second;
            return exact;
        default:
            return first + second;
    }
}

// Rounded product that compilers must evaluate as written.
static float ComputeDoubleFloatRoundedProduct(float first, float second)
{
    __target_switch
    {
        case spirv:
            return spirv_asm
            {
                %exact:$$float = OpFMul $first $second;
                OpDecorate %exact NoContraction;
                result:$$float = OpCopyObject %exact
            };
        case hlsl:
            precise float exact = first * second;
            return exact;
        default:
            return first * second;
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
#line 82 "double_float.lusl"
DoubleFloat ComputeDoubleFloatQuickTwoSum(float first, float second)
{
    float sum = ComputeDoubleFloatRoundedSum(first, second);
    float error = ComputeDoubleFloatRoundedSum(second, -ComputeDoubleFloatRoundedSum(sum, -first));
    DoubleFloat result = LudusDoubleFloatInit0(sum, error);
    return result;
}
#line 91 "double_float.lusl"
DoubleFloat ComputeDoubleFloatTwoSum(float first, float second)
{
    float sum = ComputeDoubleFloatRoundedSum(first, second);
    float virtualSecond = ComputeDoubleFloatRoundedSum(sum, -first);
    float virtualFirst = ComputeDoubleFloatRoundedSum(sum, -virtualSecond);
    float errorFirst = ComputeDoubleFloatRoundedSum(first, -virtualFirst);
    float errorSecond = ComputeDoubleFloatRoundedSum(second, -virtualSecond);
    DoubleFloat result = LudusDoubleFloatInit0(sum, ComputeDoubleFloatRoundedSum(errorFirst, errorSecond));
    return result;
}
#line 103 "double_float.lusl"
static const uint DOUBLE_FLOAT_LEADING_HALF_MASK = 4294963200u;
#line 107 "double_float.lusl"
float ComputeDoubleFloatProductError(float first, float second, float product)
{
    if (HasDoubleFloatFusedProduct() == true)
    {
#line 110 "double_float.lusl"
        return fma(first, second, -product);
    }
#line 111 "double_float.lusl"
    float firstHigh = asfloat(asuint(first) & DOUBLE_FLOAT_LEADING_HALF_MASK);
    float firstLow = ComputeDoubleFloatRoundedSum(first, -firstHigh);
    float secondHigh = asfloat(asuint(second) & DOUBLE_FLOAT_LEADING_HALF_MASK);
    float secondLow = ComputeDoubleFloatRoundedSum(second, -secondHigh);
    float error = ComputeDoubleFloatRoundedSum(ComputeDoubleFloatRoundedProduct(firstHigh, secondHigh), -product);
    error = ComputeDoubleFloatRoundedSum(error, ComputeDoubleFloatRoundedProduct(firstHigh, secondLow));
    error = ComputeDoubleFloatRoundedSum(error, ComputeDoubleFloatRoundedProduct(firstLow, secondHigh));
    error = ComputeDoubleFloatRoundedSum(error, ComputeDoubleFloatRoundedProduct(firstLow, secondLow));
    return error;
}
#line 123 "double_float.lusl"
DoubleFloat ComputeDoubleFloatTwoProduct(float first, float second)
{
    float product = ComputeDoubleFloatRoundedProduct(first, second);
    float error = ComputeDoubleFloatProductError(first, second, product);
    DoubleFloat result = LudusDoubleFloatInit0(product, error);
    return result;
}
#line 132 "double_float.lusl"
DoubleFloat MakeDoubleFloat(float value)
{
    DoubleFloat result = LudusDoubleFloatInit0(value, 0.0f);
    return result;
}
#line 140 "double_float.lusl"
DoubleFloat MakeDoubleFloat(float high, float low)
{
    if (low == 0.0f)
    {
        DoubleFloat result = LudusDoubleFloatInit0(high, 0.0f);
        return result;
    }
    return ComputeDoubleFloatTwoSum(high, low);
}
#line 151 "double_float.lusl"
DoubleFloat SubtractFloat32Exact(float first, float second)
{
    return ComputeDoubleFloatTwoSum(first, -second);
}
#line 157 "double_float.lusl"
float RoundDoubleFloatToFloat32(DoubleFloat value)
{
    return value.High + value.Low;
}
#line 163 "double_float.lusl"
DoubleFloat NegateDoubleFloat(DoubleFloat value)
{
    DoubleFloat result = LudusDoubleFloatInit0(-value.High, -value.Low);
    return result;
}
#line 170 "double_float.lusl"
DoubleFloat ComputeDoubleFloatAbs(DoubleFloat value)
{
    if ((value.High < 0.0f) || ((value.High == 0.0f) && (value.Low < 0.0f)))
    {
#line 173 "double_float.lusl"
        return NegateDoubleFloat(value);
    }
#line 174 "double_float.lusl"
    return value;
}
#line 179 "double_float.lusl"
DoubleFloat AddDoubleFloat(DoubleFloat first, DoubleFloat second)
{
    DoubleFloat sumHigh = ComputeDoubleFloatTwoSum(first.High, second.High);
    DoubleFloat sumLow = ComputeDoubleFloatTwoSum(first.Low, second.Low);
    float cross = sumHigh.Low + sumLow.High;
    DoubleFloat middle = ComputeDoubleFloatQuickTwoSum(sumHigh.High, cross);
    float residual = sumLow.Low + middle.Low;
    return ComputeDoubleFloatQuickTwoSum(middle.High, residual);
}
#line 191 "double_float.lusl"
DoubleFloat AddDoubleFloat(DoubleFloat first, float second)
{
    DoubleFloat sum = ComputeDoubleFloatTwoSum(first.High, second);
    float residual = first.Low + sum.Low;
    return ComputeDoubleFloatQuickTwoSum(sum.High, residual);
}
#line 199 "double_float.lusl"
DoubleFloat SubtractDoubleFloat(DoubleFloat first, DoubleFloat second)
{
    return AddDoubleFloat(first, NegateDoubleFloat(second));
}
#line 205 "double_float.lusl"
DoubleFloat SubtractDoubleFloat(DoubleFloat first, float second)
{
    return AddDoubleFloat(first, -second);
}
#line 212 "double_float.lusl"
DoubleFloat MultiplyDoubleFloat(DoubleFloat first, DoubleFloat second)
{
    DoubleFloat product = ComputeDoubleFloatTwoProduct(first.High, second.High);
    float lowLow = first.Low * second.Low;
    float crossFirst = fma(first.High, second.Low, lowLow);
    float crossSecond = fma(first.Low, second.High, crossFirst);
    float combinedLow = product.Low + crossSecond;
    return ComputeDoubleFloatQuickTwoSum(product.High, combinedLow);
}
#line 224 "double_float.lusl"
DoubleFloat MultiplyDoubleFloat(DoubleFloat first, float second)
{
    DoubleFloat product = ComputeDoubleFloatTwoProduct(first.High, second);
    float combinedLow = fma(first.Low, second, product.Low);
    return ComputeDoubleFloatQuickTwoSum(product.High, combinedLow);
}
#line 233 "double_float.lusl"
DoubleFloat DivideDoubleFloat(DoubleFloat numerator, DoubleFloat denominator)
{
    float quotientHigh = numerator.High / denominator.High;
    DoubleFloat product = MultiplyDoubleFloat(denominator, quotientHigh);
    DoubleFloat residual = SubtractDoubleFloat(numerator, product);
    float quotientLow = residual.High / denominator.High;
    return ComputeDoubleFloatQuickTwoSum(quotientHigh, quotientLow);
}
#line 244 "double_float.lusl"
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
#line 257 "double_float.lusl"
DoubleFloat ComputeDoubleFloatSquareRoot(DoubleFloat value)
{
    if ((value.High == 0.0f) && (value.Low == 0.0f))
    {
#line 260 "double_float.lusl"
        return MakeDoubleFloat(0.0f);
    }
#line 261 "double_float.lusl"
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
#line 277 "double_float.lusl"
DoubleFloat ComputeDoubleFloatDistance(float3 first, float3 second)
{
    DoubleFloat deltaX = SubtractFloat32Exact(second.x, first.x);
    DoubleFloat deltaY = SubtractFloat32Exact(second.y, first.y);
    DoubleFloat deltaZ = SubtractFloat32Exact(second.z, first.z);
    DoubleFloat sumXY = AddDoubleFloat(MultiplyDoubleFloat(deltaX, deltaX), MultiplyDoubleFloat(deltaY, deltaY));
    DoubleFloat squared = AddDoubleFloat(sumXY, MultiplyDoubleFloat(deltaZ, deltaZ));
    return ComputeDoubleFloatSquareRoot(squared);
}
#line 288 "double_float.lusl"
DoubleFloat ComputeDoubleFloatFloor(DoubleFloat value)
{
    float floorHigh = floor(value.High);
    float floorLow = 0.0f;
    if (floorHigh == value.High)
    {
#line 293 "double_float.lusl"
        floorLow = floor(value.Low);
    }
#line 294 "double_float.lusl"
    return MakeDoubleFloat(floorHigh, floorLow);
}
#line 298 "double_float.lusl"
DoubleFloat WrapDoubleFloatUnitCycles(DoubleFloat cycles)
{
    DoubleFloat whole = ComputeDoubleFloatFloor(cycles);
    DoubleFloat fractional = SubtractDoubleFloat(cycles, whole);
    if ((fractional.High >= 1.0f) && (fractional.Low >= 0.0f))
    {
#line 303 "double_float.lusl"
        fractional = SubtractDoubleFloat(fractional, 1.0f);
    }
#line 304 "double_float.lusl"
    if ((fractional.High < 0.0f) || ((fractional.High == 0.0f) && (fractional.Low < 0.0f)))
    {
#line 305 "double_float.lusl"
        fractional = AddDoubleFloat(fractional, 1.0f);
    }
#line 306 "double_float.lusl"
    return fractional;
}
#line 311 "double_float.lusl"
DoubleFloat ComputeDoubleFloatFractionalCycles(DoubleFloat distance, DoubleFloat wavelength)
{
    return WrapDoubleFloatUnitCycles(DivideDoubleFloat(distance, wavelength));
}
#line 318 "double_float.lusl"
Complex32 EvaluateDoubleFloatPhase(DoubleFloat cycles)
{
    DoubleFloat unitCycles = WrapDoubleFloatUnitCycles(cycles);
    DoubleFloat quarterScaled = AddDoubleFloat(MultiplyDoubleFloat(unitCycles, DOUBLE_FLOAT_QUARTER_CYCLES_PER_TURN), 0.5f);
#line 323 "double_float.lusl"
    float quadrantFloat = floor(quarterScaled.High);
    float quadrantAdjust = (quadrantFloat == quarterScaled.High) ? floor(quarterScaled.Low) : 0.0f;
    float roundedQuarter = quadrantFloat + quadrantAdjust;
    DoubleFloat reducedCycles = SubtractDoubleFloat(unitCycles, roundedQuarter * DOUBLE_FLOAT_QUARTER_CYCLE);
    float angle = RoundDoubleFloatToFloat32(MultiplyDoubleFloat(reducedCycles, DOUBLE_FLOAT_TAU));
    float square = angle * angle;
    float cosinePolynomial = fma(fma(fma(fma(DOUBLE_FLOAT_COS_TERM_10, square, DOUBLE_FLOAT_COS_TERM_8), square, DOUBLE_FLOAT_COS_TERM_6), square, DOUBLE_FLOAT_COS_TERM_4), square, DOUBLE_FLOAT_COS_TERM_2);
#line 335 "double_float.lusl"
    float cosine = fma(cosinePolynomial, square, 1.0f);
    float sinePolynomial = fma(fma(fma(fma(DOUBLE_FLOAT_SIN_TERM_11, square, DOUBLE_FLOAT_SIN_TERM_9), square, DOUBLE_FLOAT_SIN_TERM_7), square, DOUBLE_FLOAT_SIN_TERM_5), square, DOUBLE_FLOAT_SIN_TERM_3);
#line 342 "double_float.lusl"
    float sine = fma(sinePolynomial * square, angle, angle);
    uint quadrant = uint(int(roundedQuarter)) & DOUBLE_FLOAT_QUADRANT_MASK;
    if (quadrant == 0u)
    {
#line 345 "double_float.lusl"
        return MakeComplex32(cosine, sine);
    }
#line 346 "double_float.lusl"
    if (quadrant == 1u)
    {
#line 347 "double_float.lusl"
        return MakeComplex32(-sine, cosine);
    }
#line 348 "double_float.lusl"
    if (quadrant == 2u)
    {
#line 349 "double_float.lusl"
        return MakeComplex32(-cosine, -sine);
    }
#line 350 "double_float.lusl"
    return MakeComplex32(sine, -cosine);
}
#line 354 "double_float.lusl"
bool IsDoubleFloatEqual(DoubleFloat first, DoubleFloat second)
{
    return (first.High == second.High) && (first.Low == second.Low);
}
#line 360 "double_float.lusl"
bool IsDoubleFloatLess(DoubleFloat first, DoubleFloat second)
{
    return (first.High < second.High) || ((first.High == second.High) && (first.Low < second.Low));
}
#line 366 "double_float.lusl"
bool IsDoubleFloatLessOrEqual(DoubleFloat first, DoubleFloat second)
{
    return (first.High < second.High) || ((first.High == second.High) && (first.Low <= second.Low));
}
#line 372 "double_float.lusl"
bool IsDoubleFloatGreater(DoubleFloat first, DoubleFloat second)
{
    return IsDoubleFloatLess(second, first);
}
#line 378 "double_float.lusl"
bool IsDoubleFloatGreaterOrEqual(DoubleFloat first, DoubleFloat second)
{
    return IsDoubleFloatLessOrEqual(second, first);
}
#line 384 "double_float.lusl"
int CompareDoubleFloat(DoubleFloat first, DoubleFloat second)
{
    if (IsDoubleFloatLess(first, second) == true)
    {
#line 387 "double_float.lusl"
        return (-1);
    }
#line 388 "double_float.lusl"
    if (IsDoubleFloatGreater(first, second) == true)
    {
#line 389 "double_float.lusl"
        return 1;
    }
#line 390 "double_float.lusl"
    return 0;
}
// clang-format on
