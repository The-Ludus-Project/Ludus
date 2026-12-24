// Generated from math.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// GPU counterparts of FoundationMath operations.
// Slang 2026.1.2 misrounds longer decimal literals for pi, its reciprocal and ln(2) in SPIR-V and DXIL.
// The golden angle pi * (3 - sqrt(5)), which spreads successive azimuths of a sunflower (Vogel) disk evenly.
// Thanks to Milton Abramowitz and Irene A. Stegun (eds.), Handbook of Mathematical
// Functions, NBS Applied Mathematics Series 55 (1964), p.299, equation 7.1.26:
// https://digital.library.unt.edu/ark:/67531/metadc40302/ . Independently evaluate
// the published erf approximation (real-arithmetic absolute error <= 1.5e-7).
// Binary32 rounding adds to that bound; CPU libm remains the independent oracle.
// Finite test on the representation, which fast-math compilation cannot assume away.
// Strip the sign bit before comparing the IEEE binary32 infinity and NaN encodings.
// A unit (cos, sin) pair for a finite angle in turns. Evaluate Taylor series through sine x^9 and
// cosine x^8 after reducing to the nearest quadrant, where |x| <= pi/4. This keeps both the
// phase and length accurate on backends with lower-precision sine and cosine instructions.
// Arctangent within 3 ulp on every backend, measured against float64 over float32 inputs of
// magnitude 1e-6 to 1e6. Vulkan bounds atan only to 4096 ulp; Mesa lowers it to a polynomial
// whose absolute error reaches 3.3e-6 near |x| = 1 on lavapipe 25.2, and differences of such
// angles lose that much in every result. Thanks to Stephen L. Moshier, Cephes Math Library,
// single precision atanf.c, https://www.netlib.org/cephes/ (single.tgz): reduction by
// tan(3 pi / 8) and tan(pi / 8) to |x| <= tan(pi / 8), then its odd degree-9 polynomial.
// Odd polynomial coefficients of x^9, x^7, x^5 and x^3; the x coefficient is one.
// Standard normal quantile. Thanks to Michael J. Wichura, "Algorithm AS 241: The Percentage Points of the Normal
// Distribution", Journal of the Royal Statistical Society, Series C (Applied Statistics) 37(3), 1988, pp. 477-484,
// https://doi.org/10.2307/2347330 : PPND16's three degree-7 rational approximations, with the published coefficients.
// The GPU counterpart of ComputeStandardNormalQuantile(float32) in ludus/foundation/math/scalar.hpp, which evaluates
// the same polynomials in the same Horner order; scalar_tests.cpp checks that overload against the float64 one and
// the normal CDF. Each helper lists its coefficients from the highest degree to the constant term.
// Decode a channel known to be in [0, 1]. Thanks to W3C, "CSS Color Module
// Level 4", section 10.2, https://www.w3.org/TR/css-color-4/#predefined-sRGB,
// for the piecewise transfer. GPU pow/division can round encoded white above one;
// preserve exact endpoints and bound only normalized color, never radiance.
// Match the bounded CPU contract for callers with unvalidated input.
// Exact 32x32->64-bit product from 16-bit limbs, because WGSL has no 64-bit
// integers. Every partial sum stays below 2^32: a limb product is at most
// (2^16-1)^2 = 2^32-2^17+1 and each added carry/middle term is below 2^16.
// Addressed random v1 for kernels: a bit-exact port of FoundationMath's
// ludus/foundation/math/addressed_random.hpp, not a separate visual hash.
// docs/architecture/randomness.md#gpu-addressed-sampling owns the contract;
// renderer GPU tests compare this code with the CPU reference and pinned
// Random123 known answers. The owner's C++ constants define these values;
// those tests read the shader copies back and compare them.
// Largest Dimension in layout v1 (the CPU field is uint16).
// Retry budget of TrySampleRandomBounded: attempts 0..65535.
// CPU RandomAddress with Scope split into (low32, high32) words. WGSL has no
// uint64, so a 64-bit scope is carried as two explicit words; a 32-bit owner
// identity passes uint2(identity, 0). Dimension must not exceed
// RANDOM_MAX_DIMENSION. Check IsRandomAddressInRange (or use the bounded sampler,
// which checks it) before relying on a computed dimension.
// Thanks to John K. Salmon et al., "Parallel Random Numbers: As Easy as 1, 2, 3",
// SC11 (2011), section 4.3, Philox4x32-10; constants and round order match the
// CPU reference, which pins Random123 revision 9545ff6413f258be2f04c1d319d99aaef7521150.
// https://www.thesalmons.org/john/random123/papers/random123sc11.pdf
// key.x/key.y are the low/high words of the CPU RandomKey value.
// Layout v1 packing. Masking the dimension to 16 bits makes an out-of-range
// dimension alias dimension % 65536, exactly like CPU uint16 narrowing; it can
// never spill into the attempt bits [16,31] and alias another address's retry.
// CPU SampleUInt32: attempt zero, lane Dimension & 3.
// CPU SampleFloat01 and PCG v1 float conversion: high 24 bits times 2^-24, [0,1).
// The Slang generic also accepts the SDK parity fixture's forced rejection sources.
// CPU TrySampleBounded in [0,bound). Also returns false for an address outside
// layout v1, so a computed dimension cannot wrap silently here.
// Shift binary32 exponents before summing, including when the largest weight is subnormal.
// UV-derived frame used by renderer raster and ray profiles; see
// docs/architecture/renderer-systems.md#material-and-lighting-fidelity.
// Orthonormalizes against the supplied unit normal, preserving mirrored UV sign.
// Numerically degenerate frames return the original normal without perturbation.
// Input vectors use Slang copy-in semantics; local edge normalization does not
// modify the caller. Do not use inout to express read-only input or avoid copies.
// Thanks to the Slang project, Language Reference, "Declarations", Parameters:
// https://docs.shader-slang.org/en/stable/external/slang/docs/language-reference/declarations.html#parameters
// Slang-only aliases, 8-bit and unsigned maximum constants and generic type/value parameters.
/// A linear RGB color. The alias names a float3 value as a color: the code editor shows a color
/// swatch and picker for its literals (`ColorRgb tint = float3(1, 0.5, 0.25);`). LUSL tags the
/// same values `float32x3<LinearRgb>` (foundation_math.luslh).
typealias ColorRgb = float3;
/// A linear RGB color with alpha in w, as ColorRgb; LUSL writes `float32x4<LinearRgb>`.
typealias ColorRgba = float4;

/// Least signed 8-bit integer. Available in Slang.
static const int8_t INT8_MIN = -128;
/// Greatest signed 8-bit integer. Available in Slang.
static const int8_t INT8_MAX = 127;
/// Greatest unsigned 8-bit integer. Available in Slang.
static const uint8_t UINT8_MAX = 255;
/// Greatest unsigned 64-bit integer.
static const uint64_t UINT64_MAX = 0xffffffffffffffffull;

// Raw word for one rejection attempt; lets tests force rejection and exhaustion
// through the same loop that production sampling uses.
interface IRandomAttemptSource
{
    uint Draw(uint attempt);
};

struct AddressedRandomAttemptSource : IRandomAttemptSource
{
    uint2 Key;
    RandomAddress Address;
    uint Draw(uint attempt)
    {
        return Philox4x32(PackRandomCounter(Address, attempt), Key)[Address.Dimension & 3];
    }
};

// Thanks to Daniel Lemire, "Fast Random Integer Generation in an Interval",
// ACM TOMACS 29(1), 2019, Algorithm 5 (https://arxiv.org/abs/1805.10941), as in
// the CPU mapper. Returns false for bound zero or after RANDOM_ATTEMPT_COUNT
// rejected attempts, and outValue is then zero; callers must branch on the result
// rather than treat any value as a sentinel.
bool TrySampleRandomBoundedFrom<Source : IRandomAttemptSource>(Source source, uint bound, out uint outValue)
{
    outValue = 0;
    if (bound == 0)
        return false;
    uint threshold = (0u - bound) % bound;
    for (uint attempt = 0; attempt < RANDOM_ATTEMPT_COUNT; ++attempt)
    {
        uint productLow;
        uint productHigh;
        MultiplyWide(source.Draw(attempt), bound, productLow, productHigh);
        if (productLow >= threshold)
        {
            outValue = productHigh;
            return true;
        }
    }
    return false;
}

/// Sample a zero-based index from finite, nonnegative weights and a uniform draw in [0, 1).
/// Returns false and sets outIndex to zero if the draw or weights are invalid or the total is zero.
bool TrySampleWeightedIndex<let WeightCount : int>(in float weights[WeightCount], float randomValue, out uint outIndex)
{
    outIndex = 0;
    const uint randomBits = asuint(randomValue);
    if (randomBits >= asuint(1.0f) && (randomBits & FLOAT_MAGNITUDE_BITS) != 0)
        return false;

    uint largestWeightBits = 0;
    for (int index = 0; index < WeightCount; ++index)
    {
        const uint weightBits = asuint(weights[index]);
        const uint magnitudeBits = weightBits & FLOAT_MAGNITUDE_BITS;
        if (IsFiniteBits(weights[index]) == false || (weightBits != magnitudeBits && magnitudeBits != 0))
            return false;
        largestWeightBits = max(largestWeightBits, magnitudeBits);
    }
    if (largestWeightBits == 0)
        return false;

    const int exponentOffset = ComputeWeightExponentOffset(largestWeightBits);
    const float subnormalScale = ComputeSubnormalWeightScale(exponentOffset);
    float totalWeight = 0;
    for (int index = 0; index < WeightCount; ++index)
        totalWeight += ScaleNonnegativeWeight(weights[index], exponentOffset, subnormalScale);

    // As in SelectTileEmitter, the first inclusive prefix strictly above the draw owns the sample.
    const float target = randomValue * totalWeight;
    float cumulativeWeight = 0;
    for (int index = 0; index < WeightCount; ++index)
    {
        const float previousWeight = cumulativeWeight;
        cumulativeWeight += ScaleNonnegativeWeight(weights[index], exponentOffset, subnormalScale);
        if (cumulativeWeight > previousWeight)
        {
            // Keep the last nonempty interval if the target rounds up to the total.
            outIndex = uint(index);
            if (cumulativeWeight > target)
                break;
        }
    }
    return true;
}
int LudusMathWrap0(int a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) - asuint(b));
    default:
        return a - b;
    }
}
int LudusMathWrap1(int a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) + asuint(b));
    default:
        return a + b;
    }
}
#line 5 "math.lusl"
static const float PI = 3.14159265358979323846f;
#line 7 "math.lusl"
static const float TAU = 2.0f * PI;
#line 9 "math.lusl"
static const float HALF_PI = 0.5f * PI;
#line 11 "math.lusl"
static const float QUARTER_PI = 0.5f * HALF_PI;
#line 13 "math.lusl"
static const float INV_PI = 0.31830988618379067154f;
#line 15 "math.lusl"
static const float INV_TAU = 0.5f * INV_PI;
#line 17 "math.lusl"
static const float DEGREES_TO_RADIANS = 0.01745329251994329577f;
#line 19 "math.lusl"
static const float RADIANS_TO_DEGREES = 57.29577951308232087680f;
#line 21 "math.lusl"
static const float E = 2.71828182845904523536f;
#line 23 "math.lusl"
static const float LN_2 = 0.69314718055994530942f;
#line 25 "math.lusl"
static const float LN_10 = 2.30258509299404568402f;
#line 27 "math.lusl"
static const float LOG2_E = 1.44269504088896340736f;
#line 29 "math.lusl"
static const float LOG10_E = 0.43429448190325182765f;
#line 31 "math.lusl"
static const float SQRT_2 = 1.41421356237309504880f;
#line 33 "math.lusl"
static const float INV_SQRT_2 = 0.70710678118654752440f;
#line 38 "math.lusl"
static const double PI_F64 = 3.141592653589793l;
#line 40 "math.lusl"
static const double TAU_F64 = 2.0l * PI_F64;
#line 42 "math.lusl"
static const double HALF_PI_F64 = 0.5l * PI_F64;
#line 44 "math.lusl"
static const double QUARTER_PI_F64 = 0.5l * HALF_PI_F64;
#line 46 "math.lusl"
static const double INV_PI_F64 = 0.3183098861837907l;
#line 48 "math.lusl"
static const double INV_TAU_F64 = 0.5l * INV_PI_F64;
#line 50 "math.lusl"
static const double DEGREES_TO_RADIANS_F64 = 0.017453292519943295769236907684886127l;
#line 52 "math.lusl"
static const double RADIANS_TO_DEGREES_F64 = 57.29577951308232087679815481410517033l;
#line 54 "math.lusl"
static const double E_F64 = 2.718281828459045235360287471352662498l;
#line 56 "math.lusl"
static const double LN_2_F64 = 0.6931471805599453l;
#line 58 "math.lusl"
static const double LN_10_F64 = 2.302585092994045684017991454684364208l;
#line 60 "math.lusl"
static const double LOG2_E_F64 = 1.442695040888963407359924681001892137l;
#line 62 "math.lusl"
static const double LOG10_E_F64 = 0.434294481903251827651128918916605082l;
#line 64 "math.lusl"
static const double SQRT_2_F64 = 1.414213562373095048801688724209698079l;
#line 66 "math.lusl"
static const double INV_SQRT_2_F64 = 0.707106781186547524400844362104849039l;
#line 69 "math.lusl"
static const half FLOAT16_EPSILON = 0.0009765625h;
#line 71 "math.lusl"
static const half FLOAT16_MIN_NORMAL = 6.103515625e-05h;
#line 73 "math.lusl"
static const half FLOAT16_MAX = 65504.0h;
#line 75 "math.lusl"
static const float FLOAT32_EPSILON = 1.1920928955078125e-07f;
#line 77 "math.lusl"
static const float FLOAT32_MIN_NORMAL = 1.1754943508222875e-38f;
#line 79 "math.lusl"
static const float FLOAT32_MAX = 3.4028234663852886e+38f;
#line 81 "math.lusl"
static const double FLOAT64_EPSILON = 2.220446049250313e-16l;
#line 83 "math.lusl"
static const double FLOAT64_MIN_NORMAL = 2.2250738585072014e-308l;
#line 85 "math.lusl"
static const double FLOAT64_MAX = 1.7976931348623157e+308l;
#line 88 "math.lusl"
static const int16_t INT16_MIN = int16_t((-32768));
#line 90 "math.lusl"
static const int16_t INT16_MAX = int16_t(32767);
#line 92 "math.lusl"
static const uint16_t UINT16_MAX = uint16_t(65535u);
#line 94 "math.lusl"
static const int INT32_MIN = (-2147483647 - 1);
#line 96 "math.lusl"
static const int INT32_MAX = 2147483647;
#line 98 "math.lusl"
static const uint UINT32_MAX = 4294967295u;
#line 100 "math.lusl"
static const int64_t INT64_MIN = (-9223372036854775807ll - 1ll);
#line 102 "math.lusl"
static const int64_t INT64_MAX = 9223372036854775807ll;
#line 110 "math.lusl"
static const float GOLDEN_ANGLE_RADIANS = 2.39996322972865332f;
#line 116 "math.lusl"
static const float ERROR_FUNCTION_P = 0.3275911f;
static const float ERROR_FUNCTION_A1 = 0.254829592f;
static const float ERROR_FUNCTION_A2 = -0.284496736f;
static const float ERROR_FUNCTION_A3 = 1.421413741f;
static const float ERROR_FUNCTION_A4 = -1.453152027f;
static const float ERROR_FUNCTION_A5 = 1.061405429f;
float ComputeErrorFunction(float value)
{
    if (value == 0.0f)
    {
#line 125 "math.lusl"
        return value;
    }
#line 126 "math.lusl"
    float magnitude = abs(value);
    float t = 1.0f / (1.0f + (ERROR_FUNCTION_P * magnitude));
    float polynomial = ((((((((ERROR_FUNCTION_A5 * t) + ERROR_FUNCTION_A4) * t) + ERROR_FUNCTION_A3) * t) + ERROR_FUNCTION_A2) * t) + ERROR_FUNCTION_A1) * t;
#line 132 "math.lusl"
    float result = 1.0f - (polynomial * exp((-magnitude) * magnitude));
    return (value < 0.0f) ? (-result) : result;
}
static const uint FLOAT_EXPONENT_BITS = 2139095040u;
#line 137 "math.lusl"
bool IsFiniteBits(float value)
{
    return (asuint(value) & FLOAT_EXPONENT_BITS) != FLOAT_EXPONENT_BITS;
}
bool IsFiniteBits(float2 value)
{
    return (IsFiniteBits(value.x) == true) && (IsFiniteBits(value.y) == true);
}
bool IsFiniteBits(float4 value)
{
    return (((IsFiniteBits(value.x) == true) && (IsFiniteBits(value.y) == true)) && (IsFiniteBits(value.z) == true)) && (IsFiniteBits(value.w) == true);
}
bool IsFiniteBits(float3 value)
{
    return ((IsFiniteBits(value.x) == true) && (IsFiniteBits(value.y) == true)) && (IsFiniteBits(value.z) == true);
}
#line 154 "math.lusl"
static const uint FLOAT_MAGNITUDE_BITS = 2147483647u;
bool IsNanBits(float value)
{
    return (asuint(value) & FLOAT_MAGNITUDE_BITS) > FLOAT_EXPONENT_BITS;
}
bool IsInfBits(float value)
{
    return (asuint(value) & FLOAT_MAGNITUDE_BITS) == FLOAT_EXPONENT_BITS;
}
#line 166 "math.lusl"
bool NearlyEqual(float first, float second, float absoluteTolerance, float relativeTolerance)
{
    if ((((((IsFiniteBits(first) == false) || (IsFiniteBits(second) == false)) || (IsFiniteBits(absoluteTolerance) == false)) || (IsFiniteBits(relativeTolerance) == false)) || (absoluteTolerance < 0.0f)) || (relativeTolerance < 0.0f))
    {
#line 171 "math.lusl"
        return false;
    }
#line 174 "math.lusl"
    float difference = abs(first - second);
    float scale = max(abs(first), abs(second));
    if (IsFiniteBits(difference) == false)
    {
#line 180 "math.lusl"
        if (relativeTolerance >= 2.0f)
        {
            return true;
        }
        float halfDifference = abs((first * 0.5f) - (second * 0.5f));
        float halfScale = scale * 0.5f;
        return halfDifference <= (relativeTolerance * halfScale);
    }
    return difference <= max(absoluteTolerance, relativeTolerance * scale);
}
#line 193 "math.lusl"
bool NearlyEqual(float3 firstWorld, float3 secondWorld, float toleranceWorld)
{
    if ((((IsFiniteBits(firstWorld) == false) || (IsFiniteBits(secondWorld) == false)) || (IsFiniteBits(toleranceWorld) == false)) || (toleranceWorld < 0.0f))
    {
#line 198 "math.lusl"
        return false;
    }
#line 201 "math.lusl"
    float3 differenceWorld = abs(firstWorld - secondWorld);
    if (any(differenceWorld > float3(toleranceWorld)) == true)
    {
        return false;
    }
    if (toleranceWorld == 0.0f)
    {
        return true;
    }
#line 212 "math.lusl"
    float3 normalizedDifference = differenceWorld / toleranceWorld;
    return dot(normalizedDifference, normalizedDifference) <= 1.0f;
}
#line 216 "math.lusl"
float3 NormalizeOrZero(float3 v)
{
    float s = dot(v, v);
    return (s > 0.0f) ? (v * rsqrt(s)) : float3(0.0f);
}
#line 224 "math.lusl"
static const uint THREE_QUARTER_TURN_QUADRANT = 3u;
float2 ComputeUnitAzimuth(float angleTurns)
{
    uint QUADRANT_COUNT = 4u;
    float QUARTER_TURN = 0.25f;
    float SINE_CUBIC = (-1.0f) / 6.0f;
    float SINE_QUINTIC = 1.0f / 120.0f;
    float SINE_SEPTIC = (-1.0f) / 5040.0f;
    float SINE_NONIC = 1.0f / 362880.0f;
    float COSINE_QUARTIC = 1.0f / 24.0f;
    float COSINE_SEXTIC = (-1.0f) / 720.0f;
    float COSINE_OCTIC = 1.0f / 40320.0f;
    float wrappedTurns = frac(angleTurns);
    uint nearestQuadrant = uint(floor((wrappedTurns * float(QUADRANT_COUNT)) + 0.5f));
    float angleRadians = (wrappedTurns - (QUARTER_TURN * float(nearestQuadrant))) * TAU;
    float square = angleRadians * angleRadians;
    float sine = angleRadians * (1.0f + (square * (SINE_CUBIC + (square * (SINE_QUINTIC + (square * (SINE_SEPTIC + (square * SINE_NONIC))))))));
#line 242 "math.lusl"
    float cosine = 1.0f + (square * ((-0.5f) + (square * (COSINE_QUARTIC + (square * (COSINE_SEXTIC + (square * COSINE_OCTIC)))))));
    float2 pair = normalize(float2(cosine, sine));
    switch (nearestQuadrant)
    {
    case 1u:
        {
#line 247 "math.lusl"
            return float2(-pair.y, pair.x);
        }
#line 248 "math.lusl"
    case 2u:
        {
#line 249 "math.lusl"
            return -pair;
        }
#line 250 "math.lusl"
    case THREE_QUARTER_TURN_QUADRANT:
        {
#line 251 "math.lusl"
            return float2(pair.y, -pair.x);
        }
#line 252 "math.lusl"
    default:
        {
#line 253 "math.lusl"
            return pair;
        }
    }
}
#line 256 "math.lusl"
bool HasPositiveComponent(float3 v)
{
    return any(v > float3(0.0f));
}
#line 266 "math.lusl"
static const float ARCTANGENT_UPPER_REDUCTION = 2.414213562373095f;
static const float ARCTANGENT_LOWER_REDUCTION = 0.4142135623730950f;
#line 269 "math.lusl"
static const float ARCTANGENT_COEFFICIENT_9 = 8.05374449538e-2f;
static const float ARCTANGENT_COEFFICIENT_7 = -1.38776856032e-1f;
static const float ARCTANGENT_COEFFICIENT_5 = 1.99777106478e-1f;
static const float ARCTANGENT_COEFFICIENT_3 = -3.33329491539e-1f;
float ComputeArctangent(float x)
{
    float magnitude = abs(x);
    float offset = 0.0f;
    float reduced = magnitude;
    if (magnitude > ARCTANGENT_UPPER_REDUCTION)
    {
        offset = 0.5f * PI;
        reduced = (-1.0f) / magnitude;
    }
    else
    {
#line 283 "math.lusl"
        if (magnitude > ARCTANGENT_LOWER_REDUCTION)
        {
            offset = 0.25f * PI;
            reduced = (magnitude - 1.0f) / (magnitude + 1.0f);
        }
    }
#line 288 "math.lusl"
    float square = reduced * reduced;
    float polynomial = (ARCTANGENT_COEFFICIENT_9 * square) + ARCTANGENT_COEFFICIENT_7;
    polynomial = (polynomial * square) + ARCTANGENT_COEFFICIENT_5;
    polynomial = (polynomial * square) + ARCTANGENT_COEFFICIENT_3;
    float result = offset + (((polynomial * square) * reduced) + reduced);
    return (x < 0.0f) ? (-result) : result;
}
#line 301 "math.lusl"
float EvaluateQuantileCentralNumerator(float x)
{
    float result = 2.5090809287301226727e+3f;
    result = (result * x) + 3.3430575583588128105e+4f;
    result = (result * x) + 6.7265770927008700853e+4f;
    result = (result * x) + 4.5921953931549871457e+4f;
    result = (result * x) + 1.3731693765509461125e+4f;
    result = (result * x) + 1.9715909503065514427e+3f;
    result = (result * x) + 1.3314166789178437745e+2f;
    result = (result * x) + 3.3871328727963666080e+0f;
    return result;
}
float EvaluateQuantileCentralDenominator(float x)
{
    float result = 5.2264952788528545610e+3f;
    result = (result * x) + 2.8729085735721942674e+4f;
    result = (result * x) + 3.9307895800092710610e+4f;
    result = (result * x) + 2.1213794301586595867e+4f;
    result = (result * x) + 5.3941960214247511077e+3f;
    result = (result * x) + 6.8718700749205790830e+2f;
    result = (result * x) + 4.2313330701600911252e+1f;
    result = (result * x) + 1.0f;
    return result;
}
float EvaluateQuantileIntermediateNumerator(float x)
{
    float result = 7.74545014278341407640e-4f;
    result = (result * x) + 2.27238449892691845833e-2f;
    result = (result * x) + 2.41780725177450611770e-1f;
    result = (result * x) + 1.27045825245236838258e+0f;
    result = (result * x) + 3.64784832476320460504e+0f;
    result = (result * x) + 5.76949722146069140550e+0f;
    result = (result * x) + 4.63033784615654529590e+0f;
    result = (result * x) + 1.42343711074968357734e+0f;
    return result;
}
float EvaluateQuantileIntermediateDenominator(float x)
{
    float result = 1.05075007164441684324e-9f;
    result = (result * x) + 5.47593808499534494600e-4f;
    result = (result * x) + 1.51986665636164571966e-2f;
    result = (result * x) + 1.48103976427480074590e-1f;
    result = (result * x) + 6.89767334985100004550e-1f;
    result = (result * x) + 1.67638483018380384940e+0f;
    result = (result * x) + 2.05319162663775882187e+0f;
    result = (result * x) + 1.0f;
    return result;
}
float EvaluateQuantileTailNumerator(float x)
{
    float result = 2.01033439929228813265e-7f;
    result = (result * x) + 2.71155556874348757815e-5f;
    result = (result * x) + 1.24266094738807843860e-3f;
    result = (result * x) + 2.65321895265761230930e-2f;
    result = (result * x) + 2.96560571828504891230e-1f;
    result = (result * x) + 1.78482653991729133580e+0f;
    result = (result * x) + 5.46378491116411436990e+0f;
    result = (result * x) + 6.65790464350110377720e+0f;
    return result;
}
float EvaluateQuantileTailDenominator(float x)
{
    float result = 2.04426310338993978564e-15f;
    result = (result * x) + 1.42151175831644588870e-7f;
    result = (result * x) + 1.84631831751005468180e-5f;
    result = (result * x) + 7.86869131145613259100e-4f;
    result = (result * x) + 1.48753612908506148525e-2f;
    result = (result * x) + 1.36929880922735805310e-1f;
    result = (result * x) + 5.99832206555887937690e-1f;
    result = (result * x) + 1.0f;
    return result;
}
#line 376 "math.lusl"
float ComputeStandardNormalQuantile(float probability)
{
    float CENTRAL_LIMIT = 0.425f;
    float CENTRAL_OFFSET = 0.180625f;
    float INTERMEDIATE_LIMIT = 5.0f;
    float INTERMEDIATE_OFFSET = 1.6f;
    if ((probability <= 0.0f) || (probability >= 1.0f))
    {
#line 383 "math.lusl"
        return 0.0f;
    }
#line 384 "math.lusl"
    float q = probability - 0.5f;
    if (abs(q) <= CENTRAL_LIMIT)
    {
        float r = CENTRAL_OFFSET - (q * q);
        return (q * EvaluateQuantileCentralNumerator(r)) / EvaluateQuantileCentralDenominator(r);
    }
#line 391 "math.lusl"
    float tail = (q < 0.0f) ? probability : (1.0f - probability);
    float r = sqrt(-log(tail));
    float magnitude;
    if (r <= INTERMEDIATE_LIMIT)
    {
        r -= INTERMEDIATE_OFFSET;
        magnitude = EvaluateQuantileIntermediateNumerator(r) / EvaluateQuantileIntermediateDenominator(r);
    }
    else
    {
        r -= INTERMEDIATE_LIMIT;
        magnitude = EvaluateQuantileTailNumerator(r) / EvaluateQuantileTailDenominator(r);
    }
    return (q < 0.0f) ? (-magnitude) : magnitude;
}
#line 410 "math.lusl"
float DecodeNormalizedSrgb(float value)
{
    float LINEAR_THRESHOLD = .04045f;
    float LINEAR_SCALE = 12.92f;
    float POWER_OFFSET = .055f;
    float POWER_SCALE = 1.055f;
    float GAMMA = 2.4f;
    if ((value == 0.0f) || (value == 1.0f))
    {
#line 418 "math.lusl"
        return value;
    }
#line 419 "math.lusl"
    float linear = (value <= LINEAR_THRESHOLD) ? (value / LINEAR_SCALE) : pow((value + POWER_OFFSET) / POWER_SCALE, GAMMA);
    return clamp(linear, 0.0f, 1.0f);
}
#line 423 "math.lusl"
float DecodeSrgb(float value)
{
    uint INVALID_COLOR_BITS = 2143289344u;
#line 429 "math.lusl"
    if (((IsFiniteBits(value) == false) || (value < 0.0f)) || (value > 1.0f))
    {
#line 430 "math.lusl"
        return asfloat(asuint(value) | INVALID_COLOR_BITS);
    }
#line 431 "math.lusl"
    return DecodeNormalizedSrgb(value);
}
#line 436 "math.lusl"
void MultiplyWide(uint a, uint b, out uint outLow, out uint outHigh)
{
    uint aLow = a & 65535u;
    uint aHigh = a >> 16u;
    uint bLow = b & 65535u;
    uint bHigh = b >> 16u;
    uint partial = aLow * bLow;
    uint lowest = partial & 65535u;
    uint carry = partial >> 16u;
    partial = (aHigh * bLow) + carry;
    uint middle = partial & 65535u;
    outHigh = partial >> 16u;
    partial = (aLow * bHigh) + middle;
    outHigh += (aHigh * bHigh) + (partial >> 16u);
    outLow = (partial << 16u) | lowest;
}
#line 459 "math.lusl"
static const uint RANDOM_ADDRESS_LAYOUT_VERSION = 1u;
static const uint RANDOM_BOUNDED_MAPPING_VERSION = 1u;
#line 462 "math.lusl"
static const uint RANDOM_MAX_DIMENSION = 65535u;
#line 464 "math.lusl"
static const uint RANDOM_ATTEMPT_COUNT = 65536u;
#line 471 "math.lusl"
struct RandomAddress
{
    uint2 Scope;
    uint Event;
    uint Dimension;
};
#line 478 "math.lusl"
RandomAddress MakeRandomAddress(uint2 scope, uint event, uint dimension)
{
    RandomAddress address;
    address.Scope = scope;
    address.Event = event;
    address.Dimension = dimension;
    return address;
}
#line 487 "math.lusl"
bool IsRandomAddressInRange(RandomAddress address)
{
    return address.Dimension <= RANDOM_MAX_DIMENSION;
}
#line 497 "math.lusl"
uint4 Philox4x32(uint4 counter, uint2 key)
{
    for (uint roundIndex = 0u; roundIndex < 10u; roundIndex++)
    {
        uint product0Low;
        uint product0High;
        uint product1Low;
        uint product1High;
        MultiplyWide(3528531795u, counter.x, product0Low, product0High);
        MultiplyWide(3449720151u, counter.z, product1Low, product1High);
        counter = uint4((product1High ^ counter.y) ^ key.x, product1Low, (product0High ^ counter.w) ^ key.y, product0Low);
        key += uint2(2654435769u, 3144134277u);
    }
    return counter;
}
#line 516 "math.lusl"
uint4 PackRandomCounter(RandomAddress address, uint attempt)
{
    return uint4(address.Scope.x, address.Scope.y, address.Event, ((address.Dimension & RANDOM_MAX_DIMENSION) >> 2u) | (attempt << 16u));
}
#line 525 "math.lusl"
uint SampleRandomUInt32(uint2 key, RandomAddress address)
{
    return Philox4x32(PackRandomCounter(address, 0u), key)[address.Dimension & 3u];
}
#line 531 "math.lusl"
float RandomFloat01(uint bits)
{
    return float(bits >> 8u) * (1.0f / 16777216.0f);
}
#line 536 "math.lusl"
float SampleRandomFloat01(uint2 key, RandomAddress address)
{
    return RandomFloat01(SampleRandomUInt32(key, address));
}
#line 554 "math.lusl"
bool TrySampleRandomBounded(uint2 key, RandomAddress address, uint bound, out uint outValue)
{
    outValue = 0u;
    if (IsRandomAddressInRange(address) == false)
    {
#line 558 "math.lusl"
        return false;
    }
#line 559 "math.lusl"
    AddressedRandomAttemptSource source;
    source.Key = key;
    source.Address = address;
    return TrySampleRandomBoundedFrom(source, bound, outValue);
}
#line 565 "math.lusl"
static const uint FLOAT_MINIMUM_NORMAL_BITS = 8388608u;
#line 567 "math.lusl"
int ComputeWeightExponentOffset(uint largestWeightBits)
{
    uint unitExponent = asuint(float(1.0f));
    uint largestExponent = largestWeightBits & FLOAT_EXPONENT_BITS;
    uint scaleExponent = max((unitExponent + unitExponent) - largestExponent, FLOAT_MINIMUM_NORMAL_BITS);
    return LudusMathWrap0(int(scaleExponent), int(unitExponent));
}
#line 575 "math.lusl"
float ComputeSubnormalWeightScale(int exponentOffset)
{
#line 578 "math.lusl"
    return (exponentOffset >= 0) ? asfloat(uint(exponentOffset) + FLOAT_MINIMUM_NORMAL_BITS) : 0.0f;
}
#line 581 "math.lusl"
float ScaleNonnegativeWeight(float weight, int exponentOffset, float subnormalScale)
{
    uint magnitudeBits = asuint(weight) & FLOAT_MAGNITUDE_BITS;
    if (magnitudeBits < FLOAT_MINIMUM_NORMAL_BITS)
    {
#line 585 "math.lusl"
        return (float(magnitudeBits) / float(FLOAT_MINIMUM_NORMAL_BITS)) * subnormalScale;
    }
#line 586 "math.lusl"
    int scaledBits = LudusMathWrap1(int(magnitudeBits), exponentOffset);
    return (scaledBits >= 8388608) ? asfloat(uint(scaledBits)) : 0.0f;
}
#line 597 "math.lusl"
float3 ApplyNormalWorld(float3 normalWorld, float3 normalTangent, float3 edgeUWorld, float3 edgeVWorld, float2 edgeUUv, float2 edgeVUv)
{
#line 606 "math.lusl"
    float uvMagnitude = max(max(abs(edgeUUv.x), abs(edgeUUv.y)), max(abs(edgeVUv.x), abs(edgeVUv.y)));
    float worldMagnitude = max(max(max(abs(edgeUWorld.x), abs(edgeUWorld.y)), abs(edgeUWorld.z)), max(max(abs(edgeVWorld.x), abs(edgeVWorld.y)), abs(edgeVWorld.z)));
#line 609 "math.lusl"
    if ((uvMagnitude <= 1e-30f) || (worldMagnitude <= 1e-30f))
    {
#line 610 "math.lusl"
        return normalWorld;
    }
#line 611 "math.lusl"
    edgeUUv /= uvMagnitude;
    edgeVUv /= uvMagnitude;
    edgeUWorld /= worldMagnitude;
    edgeVWorld /= worldMagnitude;
    float determinant = (edgeUUv.x * edgeVUv.y) - (edgeUUv.y * edgeVUv.x);
    if (abs(determinant) <= (1e-6f * max(abs(edgeUUv.x * edgeVUv.y), abs(edgeUUv.y * edgeVUv.x))))
    {
#line 617 "math.lusl"
        return normalWorld;
    }
#line 618 "math.lusl"
    float3 tangentWorld = ((edgeUWorld * edgeVUv.y) - (edgeVWorld * edgeUUv.y)) / determinant;
    float3 bitangentWorld = ((edgeVWorld * edgeUUv.x) - (edgeUWorld * edgeVUv.x)) / determinant;
    tangentWorld -= normalWorld * dot(normalWorld, tangentWorld);
    if (dot(tangentWorld, tangentWorld) <= 1e-20f)
    {
#line 622 "math.lusl"
        return normalWorld;
    }
#line 623 "math.lusl"
    tangentWorld = NormalizeOrZero(tangentWorld);
    float handedness = (dot(cross(normalWorld, tangentWorld), bitangentWorld) < 0.0f) ? (-1.0f) : 1.0f;
    bitangentWorld = cross(normalWorld, tangentWorld) * handedness;
    return NormalizeOrZero(((tangentWorld * normalTangent.x) + (bitangentWorld * normalTangent.y)) + (normalWorld * normalTangent.z));
}
// clang-format on
