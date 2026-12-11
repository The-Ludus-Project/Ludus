#pragma once

// GPU counterparts of FoundationMath operations; Slang owns shader scalar spellings.
/// Ratio of a circle's circumference to its diameter.
static const float PI = 3.14159265358979323846;
/// Full turn in radians.
static const float TAU = 2 * PI;
/// Quarter turn in radians.
static const float HALF_PI = 0.5 * PI;
/// Eighth turn in radians.
static const float QUARTER_PI = 0.5 * HALF_PI;
/// Reciprocal of pi.
static const float INV_PI = 0.31830988618379067154;
/// Reciprocal of tau.
static const float INV_TAU = 0.5 * INV_PI;
/// Multiply an angle in degrees by this factor to obtain radians.
static const float DEGREES_TO_RADIANS = 0.01745329251994329577;
/// Multiply an angle in radians by this factor to obtain degrees.
static const float RADIANS_TO_DEGREES = 57.29577951308232087680;
/// Base of the natural logarithm.
static const float E = 2.71828182845904523536;
/// Natural logarithm of two.
static const float LN_2 = 0.69314718055994530942;
/// Natural logarithm of ten.
static const float LN_10 = 2.30258509299404568402;
/// Base-two logarithm of e.
static const float LOG2_E = 1.44269504088896340736;
/// Base-ten logarithm of e.
static const float LOG10_E = 0.43429448190325182765;
/// Positive square root of two.
static const float SQRT_2 = 1.41421356237309504880;
/// Reciprocal of the positive square root of two.
static const float INV_SQRT_2 = 0.70710678118654752440;

/// A linear RGB color. The alias names a float3 value as a color: the code editor shows a color
/// swatch and picker for its literals (`ColorRgb tint = float3(1, 0.5, 0.25);`). LUSL tags the
/// same values `float32x3<LinearRgb>` (math.luslh).
typealias ColorRgb = float3;
/// A linear RGB color with alpha in w, as ColorRgb; LUSL writes `float32x4<LinearRgb>`.
typealias ColorRgba = float4;

/// Ratio of a circle's circumference to its diameter in binary64.
static const double PI_F64 = 3.141592653589793238462643383279502884l;
/// Full turn in radians in binary64.
static const double TAU_F64 = 2 * PI_F64;
/// Quarter turn in radians in binary64.
static const double HALF_PI_F64 = 0.5l * PI_F64;
/// Eighth turn in radians in binary64.
static const double QUARTER_PI_F64 = 0.5l * HALF_PI_F64;
/// Reciprocal of pi in binary64.
static const double INV_PI_F64 = 0.318309886183790671537767526745028724l;
/// Reciprocal of tau in binary64.
static const double INV_TAU_F64 = 0.5l * INV_PI_F64;
/// Multiply an angle in degrees by this binary64 factor to obtain radians.
static const double DEGREES_TO_RADIANS_F64 = 0.017453292519943295769236907684886127l;
/// Multiply an angle in radians by this binary64 factor to obtain degrees.
static const double RADIANS_TO_DEGREES_F64 = 57.29577951308232087679815481410517033l;
/// Base of the natural logarithm in binary64.
static const double E_F64 = 2.718281828459045235360287471352662498l;
/// Natural logarithm of two in binary64.
static const double LN_2_F64 = 0.693147180559945309417232121458176568l;
/// Natural logarithm of ten in binary64.
static const double LN_10_F64 = 2.302585092994045684017991454684364208l;
/// Base-two logarithm of e in binary64.
static const double LOG2_E_F64 = 1.442695040888963407359924681001892137l;
/// Base-ten logarithm of e in binary64.
static const double LOG10_E_F64 = 0.434294481903251827651128918916605082l;
/// Positive square root of two in binary64.
static const double SQRT_2_F64 = 1.414213562373095048801688724209698079l;
/// Reciprocal of the positive square root of two in binary64.
static const double INV_SQRT_2_F64 = 0.707106781186547524400844362104849039l;

/// Gap between one and the next larger binary16 value.
static const half FLOAT16_EPSILON = 0x1p-10h;
/// Smallest positive normal binary16 value.
static const half FLOAT16_MIN_NORMAL = 0x1p-14h;
/// Largest finite binary16 value.
static const half FLOAT16_MAX = 0x1.ffcp15h;
/// Gap between one and the next larger binary32 value.
static const float FLOAT32_EPSILON = 0x1p-23f;
/// Smallest positive normal binary32 value.
static const float FLOAT32_MIN_NORMAL = 0x1p-126f;
/// Largest finite binary32 value.
static const float FLOAT32_MAX = 0x1.fffffep127f;
/// Gap between one and the next larger binary64 value.
static const double FLOAT64_EPSILON = 0x1p-52l;
/// Smallest positive normal binary64 value.
static const double FLOAT64_MIN_NORMAL = 0x1p-1022l;
/// Largest finite binary64 value.
static const double FLOAT64_MAX = 0x1.fffffffffffffp1023l;

/// Least signed 8-bit integer. Available in Slang.
static const int8_t INT8_MIN = -128;
/// Greatest signed 8-bit integer. Available in Slang.
static const int8_t INT8_MAX = 127;
/// Greatest unsigned 8-bit integer. Available in Slang.
static const uint8_t UINT8_MAX = 255;
/// Least signed 16-bit integer.
static const int16_t INT16_MIN = -32768;
/// Greatest signed 16-bit integer.
static const int16_t INT16_MAX = 32767;
/// Greatest unsigned 16-bit integer.
static const uint16_t UINT16_MAX = 65535;
/// Least signed 32-bit integer.
static const int INT32_MIN = -INT32_MAX - 1;
/// Greatest signed 32-bit integer.
static const int INT32_MAX = 2147483647;
/// Greatest unsigned 32-bit integer.
static const uint UINT32_MAX = 0xffffffffu;
/// Least signed 64-bit integer.
static const int64_t INT64_MIN = -INT64_MAX - 1;
/// Greatest signed 64-bit integer.
static const int64_t INT64_MAX = 9223372036854775807ll;
/// Greatest unsigned 64-bit integer.
static const uint64_t UINT64_MAX = 0xffffffffffffffffull;

// The golden angle pi * (3 - sqrt(5)), which spreads successive azimuths of a sunflower (Vogel) disk evenly.
static const float GOLDEN_ANGLE_RADIANS = 2.39996322972865332;
// Thanks to Milton Abramowitz and Irene A. Stegun (eds.), Handbook of Mathematical
// Functions, NBS Applied Mathematics Series 55 (1964), p.299, equation 7.1.26:
// https://digital.library.unt.edu/ark:/67531/metadc40302/ . Independently evaluate
// the published erf approximation (real-arithmetic absolute error <= 1.5e-7).
// Binary32 rounding adds to that bound; CPU libm remains the independent oracle.
static const float ERROR_FUNCTION_P = 0.3275911;
static const float ERROR_FUNCTION_A1 = 0.254829592;
static const float ERROR_FUNCTION_A2 = -0.284496736;
static const float ERROR_FUNCTION_A3 = 1.421413741;
static const float ERROR_FUNCTION_A4 = -1.453152027;
static const float ERROR_FUNCTION_A5 = 1.061405429;
float ComputeErrorFunction(float value)
{
    if (value == 0)
        return value;
    float magnitude = abs(value);
    float t = 1 / (1 + ERROR_FUNCTION_P * magnitude);
    float polynomial =
        ((((ERROR_FUNCTION_A5 * t + ERROR_FUNCTION_A4) * t + ERROR_FUNCTION_A3) * t + ERROR_FUNCTION_A2) * t +
         ERROR_FUNCTION_A1) *
        t;
    float result = 1 - polynomial * exp(-magnitude * magnitude);
    return value < 0 ? -result : result;
}
static const uint FLOAT_EXPONENT_BITS = 0x7f800000u;
// Finite test on the representation, which fast-math compilation cannot assume away.
bool IsFiniteBits(float value)
{
    return (asuint(value) & FLOAT_EXPONENT_BITS) != FLOAT_EXPONENT_BITS;
}
bool IsFiniteBits(float3 value)
{
    return IsFiniteBits(value.x) == true && IsFiniteBits(value.y) == true && IsFiniteBits(value.z) == true;
}
// Strip the sign bit before comparing the IEEE binary32 infinity and NaN encodings.
static const uint FLOAT_MAGNITUDE_BITS = 0x7fffffffu;
bool IsNanBits(float value)
{
    return (asuint(value) & FLOAT_MAGNITUDE_BITS) > FLOAT_EXPONENT_BITS;
}
bool IsInfBits(float value)
{
    return (asuint(value) & FLOAT_MAGNITUDE_BITS) == FLOAT_EXPONENT_BITS;
}

/// Compare finite scalars using the larger of the absolute tolerance and the relative tolerance times the
/// larger operand magnitude. Both tolerances must be finite and nonnegative. Arithmetic uses binary32.
bool NearlyEqual(float first, float second, float absoluteTolerance, float relativeTolerance)
{
    if (IsFiniteBits(first) == false || IsFiniteBits(second) == false || IsFiniteBits(absoluteTolerance) == false ||
        IsFiniteBits(relativeTolerance) == false || absoluteTolerance < 0 || relativeTolerance < 0)
    {
        return false;
    }

    float difference = abs(first - second);
    float scale = max(abs(first), abs(second));
    if (IsFiniteBits(difference) == false)
    {
        // A finite absolute tolerance cannot cover an overflowing difference.
        // Halve the operands before subtraction so both sides can be compared in range.
        if (relativeTolerance >= 2)
        {
            return true;
        }
        float halfDifference = abs(ldexp(first, -1) - ldexp(second, -1));
        float halfScale = ldexp(scale, -1);
        return halfDifference <= relativeTolerance * halfScale;
    }
    return difference <= max(absoluteTolerance, relativeTolerance * scale);
}

/// Compare finite positions by Euclidean distance. The nonnegative, finite tolerance uses world units.
/// A zero tolerance requires coincident positions.
bool NearlyEqual(float3 firstWorld, float3 secondWorld, float toleranceWorld)
{
    if (IsFiniteBits(firstWorld) == false || IsFiniteBits(secondWorld) == false ||
        IsFiniteBits(toleranceWorld) == false || toleranceWorld < 0)
    {
        return false;
    }

    float3 differenceWorld = abs(firstWorld - secondWorld);
    if (any(differenceWorld > toleranceWorld))
    {
        return false;
    }
    if (toleranceWorld == 0)
    {
        return true;
    }

    // Scale before squaring to keep the distance test in range for large and small tolerances.
    float3 normalizedDifference = differenceWorld / toleranceWorld;
    return dot(normalizedDifference, normalizedDifference) <= 1;
}

float3 NormalizeOrZero(float3 v)
{
    float s = dot(v, v);
    return s > 0 ? v * rsqrt(s) : float3(0);
}
// A unit (cos, sin) pair for a finite angle in turns. Evaluate Taylor series through sine x^9 and
// cosine x^8 after reducing to the nearest quadrant, where |x| <= pi/4. This keeps both the
// phase and length accurate on backends with lower-precision sine and cosine instructions.
float2 ComputeUnitAzimuth(float angleTurns)
{
    static const uint QUADRANT_COUNT = 4;
    static const uint THREE_QUARTER_TURN_QUADRANT = 3;
    static const float QUARTER_TURN = 0.25;
    static const float SINE_CUBIC = -1.0 / 6;
    static const float SINE_QUINTIC = 1.0 / 120;
    static const float SINE_SEPTIC = -1.0 / 5040;
    static const float SINE_NONIC = 1.0 / 362880;
    static const float COSINE_QUARTIC = 1.0 / 24;
    static const float COSINE_SEXTIC = -1.0 / 720;
    static const float COSINE_OCTIC = 1.0 / 40320;
    float wrappedTurns = frac(angleTurns);
    uint nearestQuadrant = uint(floor(wrappedTurns * float(QUADRANT_COUNT) + 0.5));
    float angleRadians = (wrappedTurns - QUARTER_TURN * float(nearestQuadrant)) * TAU;
    float square = angleRadians * angleRadians;
    float sine = angleRadians *
                 (1 + square * (SINE_CUBIC + square * (SINE_QUINTIC + square * (SINE_SEPTIC + square * SINE_NONIC))));
    float cosine = 1 + square * (-0.5 + square * (COSINE_QUARTIC + square * (COSINE_SEXTIC + square * COSINE_OCTIC)));
    float2 pair = normalize(float2(cosine, sine));
    switch (nearestQuadrant)
    {
        case 1:
            return float2(-pair.y, pair.x);
        case 2:
            return -pair;
        case THREE_QUARTER_TURN_QUADRANT:
            return float2(pair.y, -pair.x);
        default:
            return pair;
    }
}
bool HasPositiveComponent(float3 v)
{
    return any(v > 0);
}
// Arctangent within 3 ulp on every backend, measured against float64 over float32 inputs of
// magnitude 1e-6 to 1e6. Vulkan bounds atan only to 4096 ulp; Mesa lowers it to a polynomial
// whose absolute error reaches 3.3e-6 near |x| = 1 on lavapipe 25.2, and differences of such
// angles lose that much in every result. Thanks to Stephen L. Moshier, Cephes Math Library,
// single precision atanf.c, https://www.netlib.org/cephes/ (single.tgz): reduction by
// tan(3 pi / 8) and tan(pi / 8) to |x| <= tan(pi / 8), then its odd degree-9 polynomial.
static const float ARCTANGENT_UPPER_REDUCTION = 2.414213562373095;  // tan(3 pi / 8)
static const float ARCTANGENT_LOWER_REDUCTION = 0.4142135623730950; // tan(pi / 8)
// Odd polynomial coefficients of x^9, x^7, x^5 and x^3; the x coefficient is one.
static const float ARCTANGENT_COEFFICIENT_9 = 8.05374449538e-2;
static const float ARCTANGENT_COEFFICIENT_7 = -1.38776856032e-1;
static const float ARCTANGENT_COEFFICIENT_5 = 1.99777106478e-1;
static const float ARCTANGENT_COEFFICIENT_3 = -3.33329491539e-1;
float ComputeArctangent(float x)
{
    float magnitude = abs(x);
    float offset = 0;
    float reduced = magnitude;
    if (magnitude > ARCTANGENT_UPPER_REDUCTION)
    {
        offset = 0.5 * PI;
        reduced = -1.0 / magnitude;
    }
    else if (magnitude > ARCTANGENT_LOWER_REDUCTION)
    {
        offset = 0.25 * PI;
        reduced = (magnitude - 1.0) / (magnitude + 1.0);
    }
    float square = reduced * reduced;
    float polynomial = ARCTANGENT_COEFFICIENT_9 * square + ARCTANGENT_COEFFICIENT_7;
    polynomial = polynomial * square + ARCTANGENT_COEFFICIENT_5;
    polynomial = polynomial * square + ARCTANGENT_COEFFICIENT_3;
    float result = offset + (polynomial * square * reduced + reduced);
    return x < 0 ? -result : result;
}
// Standard normal quantile. Thanks to Michael J. Wichura, "Algorithm AS 241: The Percentage Points of the Normal
// Distribution", Journal of the Royal Statistical Society, Series C (Applied Statistics) 37(3), 1988, pp. 477-484,
// https://doi.org/10.2307/2347330 : PPND16's three degree-7 rational approximations, with the published coefficients.
// The GPU counterpart of ComputeStandardNormalQuantile(float32) in ludus/foundation/math/scalar.hpp, which evaluates
// the same polynomials in the same Horner order; scalar_tests.cpp checks that overload against the float64 one and
// the normal CDF. Each helper lists its coefficients from the highest degree to the constant term.
float EvaluateQuantileCentralNumerator(float x)
{
    float result = 2.5090809287301226727e+3;
    result = result * x + 3.3430575583588128105e+4;
    result = result * x + 6.7265770927008700853e+4;
    result = result * x + 4.5921953931549871457e+4;
    result = result * x + 1.3731693765509461125e+4;
    result = result * x + 1.9715909503065514427e+3;
    result = result * x + 1.3314166789178437745e+2;
    result = result * x + 3.3871328727963666080e+0;
    return result;
}
float EvaluateQuantileCentralDenominator(float x)
{
    float result = 5.2264952788528545610e+3;
    result = result * x + 2.8729085735721942674e+4;
    result = result * x + 3.9307895800092710610e+4;
    result = result * x + 2.1213794301586595867e+4;
    result = result * x + 5.3941960214247511077e+3;
    result = result * x + 6.8718700749205790830e+2;
    result = result * x + 4.2313330701600911252e+1;
    result = result * x + 1.0;
    return result;
}
float EvaluateQuantileIntermediateNumerator(float x)
{
    float result = 7.74545014278341407640e-4;
    result = result * x + 2.27238449892691845833e-2;
    result = result * x + 2.41780725177450611770e-1;
    result = result * x + 1.27045825245236838258e+0;
    result = result * x + 3.64784832476320460504e+0;
    result = result * x + 5.76949722146069140550e+0;
    result = result * x + 4.63033784615654529590e+0;
    result = result * x + 1.42343711074968357734e+0;
    return result;
}
float EvaluateQuantileIntermediateDenominator(float x)
{
    float result = 1.05075007164441684324e-9;
    result = result * x + 5.47593808499534494600e-4;
    result = result * x + 1.51986665636164571966e-2;
    result = result * x + 1.48103976427480074590e-1;
    result = result * x + 6.89767334985100004550e-1;
    result = result * x + 1.67638483018380384940e+0;
    result = result * x + 2.05319162663775882187e+0;
    result = result * x + 1.0;
    return result;
}
float EvaluateQuantileTailNumerator(float x)
{
    float result = 2.01033439929228813265e-7;
    result = result * x + 2.71155556874348757815e-5;
    result = result * x + 1.24266094738807843860e-3;
    result = result * x + 2.65321895265761230930e-2;
    result = result * x + 2.96560571828504891230e-1;
    result = result * x + 1.78482653991729133580e+0;
    result = result * x + 5.46378491116411436990e+0;
    result = result * x + 6.65790464350110377720e+0;
    return result;
}
float EvaluateQuantileTailDenominator(float x)
{
    float result = 2.04426310338993978564e-15;
    result = result * x + 1.42151175831644588870e-7;
    result = result * x + 1.84631831751005468180e-5;
    result = result * x + 7.86869131145613259100e-4;
    result = result * x + 1.48753612908506148525e-2;
    result = result * x + 1.36929880922735805310e-1;
    result = result * x + 5.99832206555887937690e-1;
    result = result * x + 1.0;
    return result;
}
/// Inverse standard normal CDF: the x with Phi(x) = probability, for probability in the open interval (0, 1). Metal
/// compiles with fast math, so there is no NaN sentinel: 0, 1 and values outside the interval return 0. A caller
/// mapping a [0, 1) random number moves it into the open interval first.
float ComputeStandardNormalQuantile(float probability)
{
    static const float CENTRAL_LIMIT = 0.425;
    static const float CENTRAL_OFFSET = 0.180625; // 0.425^2
    static const float INTERMEDIATE_LIMIT = 5;
    static const float INTERMEDIATE_OFFSET = 1.6;
    if (probability <= 0 || probability >= 1)
        return 0;
    float q = probability - 0.5;
    if (abs(q) <= CENTRAL_LIMIT)
    {
        float r = CENTRAL_OFFSET - q * q;
        return q * EvaluateQuantileCentralNumerator(r) / EvaluateQuantileCentralDenominator(r);
    }
    // The smaller tail probability, so that 1 - probability does not cancel below the median.
    float tail = q < 0 ? probability : 1 - probability;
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
    return q < 0 ? -magnitude : magnitude;
}
// Decode a channel known to be in [0, 1]. Thanks to W3C, "CSS Color Module
// Level 4", section 10.2, https://www.w3.org/TR/css-color-4/#predefined-sRGB,
// for the piecewise transfer. GPU pow/division can round encoded white above one;
// preserve exact endpoints and bound only normalized color, never radiance.
float DecodeNormalizedSrgb(float value)
{
    static const float LINEAR_THRESHOLD = .04045;
    static const float LINEAR_SCALE = 12.92;
    static const float POWER_OFFSET = .055;
    static const float POWER_SCALE = 1.055;
    static const float GAMMA = 2.4;
    if (value == 0 || value == 1)
        return value;
    float linear = value <= LINEAR_THRESHOLD ? value / LINEAR_SCALE : pow((value + POWER_OFFSET) / POWER_SCALE, GAMMA);
    return clamp(linear, 0, 1);
}
// Match the bounded CPU contract for callers with unvalidated input.
float DecodeSrgb(float value)
{
    static const uint INVALID_COLOR_BITS = 0x7fc00000;
    // Setting every exponent bit and the quiet bit makes a NaN from any input. WGSL constant expressions
    // cannot hold NaN, so Dawn rejects a constant bitcast to NaN when it creates the shader module; derive
    // the bits from the runtime value. Its sign and other payload bits do not affect the not-finite contract.
    if (isfinite(value) == false || value < 0 || value > 1)
        return asfloat(asuint(value) | INVALID_COLOR_BITS);
    return DecodeNormalizedSrgb(value);
}
// Exact 32x32->64-bit product from 16-bit limbs, because WGSL has no 64-bit
// integers. Every partial sum stays below 2^32: a limb product is at most
// (2^16-1)^2 = 2^32-2^17+1 and each added carry/middle term is below 2^16.
void MultiplyWide(uint a, uint b, out uint outLow, out uint outHigh)
{
    uint aLow = a & 0xffff;
    uint aHigh = a >> 16;
    uint bLow = b & 0xffff;
    uint bHigh = b >> 16;
    uint partial = aLow * bLow;
    uint lowest = partial & 0xffff;
    uint carry = partial >> 16;
    partial = aHigh * bLow + carry;
    uint middle = partial & 0xffff;
    outHigh = partial >> 16;
    partial = aLow * bHigh + middle;
    outHigh += aHigh * bHigh + (partial >> 16);
    outLow = (partial << 16) | lowest;
}

// Addressed random v1 for kernels: a bit-exact port of FoundationMath's
// ludus/foundation/math/addressed_random.hpp, not a separate visual hash.
// docs/architecture/randomness.md#gpu-addressed-sampling owns the contract;
// renderer GPU tests compare this code with the CPU reference and pinned
// Random123 known answers. The owner's C++ constants define these values;
// those tests read the shader copies back and compare them.
static const uint RANDOM_ADDRESS_LAYOUT_VERSION = 1;
static const uint RANDOM_BOUNDED_MAPPING_VERSION = 1;
// Largest Dimension in layout v1 (the CPU field is uint16).
static const uint RANDOM_MAX_DIMENSION = 0xffff;
// Retry budget of TrySampleRandomBounded: attempts 0..65535.
static const uint RANDOM_ATTEMPT_COUNT = 0x10000;

// CPU RandomAddress with Scope split into (low32, high32) words. WGSL has no
// uint64, so a 64-bit scope is carried as two explicit words; a 32-bit owner
// identity passes uint2(identity, 0). Dimension must not exceed
// RANDOM_MAX_DIMENSION. Check IsRandomAddressInRange (or use the bounded sampler,
// which checks it) before relying on a computed dimension.
struct RandomAddress
{
    uint2 Scope;
    uint Event;
    uint Dimension;
};

RandomAddress MakeRandomAddress(uint2 scope, uint event, uint dimension)
{
    RandomAddress address;
    address.Scope = scope;
    address.Event = event;
    address.Dimension = dimension;
    return address;
}

bool IsRandomAddressInRange(RandomAddress address)
{
    return address.Dimension <= RANDOM_MAX_DIMENSION;
}

// Thanks to John K. Salmon et al., "Parallel Random Numbers: As Easy as 1, 2, 3",
// SC11 (2011), section 4.3, Philox4x32-10; constants and round order match the
// CPU reference, which pins Random123 revision 9545ff6413f258be2f04c1d319d99aaef7521150.
// https://www.thesalmons.org/john/random123/papers/random123sc11.pdf
// key.x/key.y are the low/high words of the CPU RandomKey value.
uint4 Philox4x32(uint4 counter, uint2 key)
{
    for (uint roundIndex = 0; roundIndex < 10; ++roundIndex)
    {
        uint product0Low;
        uint product0High;
        uint product1Low;
        uint product1High;
        MultiplyWide(0xd2511f53, counter.x, product0Low, product0High);
        MultiplyWide(0xcd9e8d57, counter.z, product1Low, product1High);
        counter = uint4(product1High ^ counter.y ^ key.x, product1Low, product0High ^ counter.w ^ key.y, product0Low);
        key += uint2(0x9e3779b9, 0xbb67ae85);
    }
    return counter;
}

// Layout v1 packing. Masking the dimension to 16 bits makes an out-of-range
// dimension alias dimension % 65536, exactly like CPU uint16 narrowing; it can
// never spill into the attempt bits [16,31] and alias another address's retry.
uint4 PackRandomCounter(RandomAddress address, uint attempt)
{
    return uint4(address.Scope.x,
                 address.Scope.y,
                 address.Event,
                 ((address.Dimension & RANDOM_MAX_DIMENSION) >> 2) | (attempt << 16));
}

// CPU SampleUInt32: attempt zero, lane Dimension & 3.
uint SampleRandomUInt32(uint2 key, RandomAddress address)
{
    return Philox4x32(PackRandomCounter(address, 0), key)[address.Dimension & 3];
}

// CPU SampleFloat01 and PCG v1 float conversion: high 24 bits times 2^-24, [0,1).
float RandomFloat01(uint bits)
{
    return float(bits >> 8) * (1.0 / 16777216.0);
}

float SampleRandomFloat01(uint2 key, RandomAddress address)
{
    return RandomFloat01(SampleRandomUInt32(key, address));
}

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

// CPU TrySampleBounded in [0,bound). Also returns false for an address outside
// layout v1, so a computed dimension cannot wrap silently here.
bool TrySampleRandomBounded(uint2 key, RandomAddress address, uint bound, out uint outValue)
{
    outValue = 0;
    if (IsRandomAddressInRange(address) == false)
        return false;
    AddressedRandomAttemptSource source;
    source.Key = key;
    source.Address = address;
    return TrySampleRandomBoundedFrom(source, bound, outValue);
}

static const uint FLOAT_MINIMUM_NORMAL_BITS = 0x00800000u;
// Shift binary32 exponents before summing, including when the largest weight is subnormal.
static int ComputeWeightExponentOffset(uint largestWeightBits)
{
    const uint unitExponent = asuint(1.0f);
    const uint largestExponent = largestWeightBits & FLOAT_EXPONENT_BITS;
    const uint scaleExponent = max(unitExponent + unitExponent - largestExponent, FLOAT_MINIMUM_NORMAL_BITS);
    return int(scaleExponent) - int(unitExponent);
}

static float ComputeSubnormalWeightScale(int exponentOffset)
{
    // Decode subnormal inputs without subnormal arithmetic.
    return exponentOffset >= 0 ? asfloat(uint(exponentOffset) + FLOAT_MINIMUM_NORMAL_BITS) : 0;
}

static float ScaleNonnegativeWeight(float weight, int exponentOffset, float subnormalScale)
{
    const uint magnitudeBits = asuint(weight) & FLOAT_MAGNITUDE_BITS;
    if (magnitudeBits < FLOAT_MINIMUM_NORMAL_BITS)
        return (float(magnitudeBits) / float(FLOAT_MINIMUM_NORMAL_BITS)) * subnormalScale;
    const int scaledBits = int(magnitudeBits) + exponentOffset;
    return scaledBits >= int(FLOAT_MINIMUM_NORMAL_BITS) ? asfloat(uint(scaledBits)) : 0;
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

// UV-derived frame used by renderer raster and ray profiles; see
// docs/architecture/renderer-systems.md#material-and-lighting-fidelity.
// Orthonormalizes against the supplied unit normal, preserving mirrored UV sign.
// Numerically degenerate frames return the original normal without perturbation.
// Input vectors use Slang copy-in semantics; local edge normalization does not
// modify the caller. Do not use inout to express read-only input or avoid copies.
// Thanks to the Slang project, Language Reference, "Declarations", Parameters:
// https://docs.shader-slang.org/en/stable/external/slang/docs/language-reference/declarations.html#parameters
float3 ApplyNormalWorld(in float3 normalWorld,
                        in float3 normalTangent,
                        in float3 edgeUWorld,
                        in float3 edgeVWorld,
                        in float2 edgeUUv,
                        in float2 edgeVUv)
{
    // Normalize edge magnitudes before solving; this makes admission independent
    // of pixel footprint, triangle size and uniform UV tiling scale.
    float uvMagnitude = max(max(abs(edgeUUv.x), abs(edgeUUv.y)), max(abs(edgeVUv.x), abs(edgeVUv.y)));
    float worldMagnitude = max(max(max(abs(edgeUWorld.x), abs(edgeUWorld.y)), abs(edgeUWorld.z)),
                               max(max(abs(edgeVWorld.x), abs(edgeVWorld.y)), abs(edgeVWorld.z)));
    if (uvMagnitude <= 1e-30 || worldMagnitude <= 1e-30)
        return normalWorld;
    edgeUUv /= uvMagnitude;
    edgeVUv /= uvMagnitude;
    edgeUWorld /= worldMagnitude;
    edgeVWorld /= worldMagnitude;
    float determinant = edgeUUv.x * edgeVUv.y - edgeUUv.y * edgeVUv.x;
    if (abs(determinant) <= 1e-6 * max(abs(edgeUUv.x * edgeVUv.y), abs(edgeUUv.y * edgeVUv.x)))
        return normalWorld;
    float3 tangentWorld = (edgeUWorld * edgeVUv.y - edgeVWorld * edgeUUv.y) / determinant;
    float3 bitangentWorld = (edgeVWorld * edgeUUv.x - edgeUWorld * edgeVUv.x) / determinant;
    tangentWorld -= normalWorld * dot(normalWorld, tangentWorld);
    if (dot(tangentWorld, tangentWorld) <= 1e-20)
        return normalWorld;
    tangentWorld = NormalizeOrZero(tangentWorld);
    float handedness = dot(cross(normalWorld, tangentWorld), bitangentWorld) < 0 ? -1 : 1;
    bitangentWorld = cross(normalWorld, tangentWorld) * handedness;
    return NormalizeOrZero(tangentWorld * normalTangent.x + bitangentWorld * normalTangent.y +
                           normalWorld * normalTangent.z);
}
