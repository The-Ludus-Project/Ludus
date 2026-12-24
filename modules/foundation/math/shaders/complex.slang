// Generated from complex.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Cartesian values, real component first. Arithmetic assumes finite inputs and representable results.
// Width-qualified names coexist with the Complex helpers in previously copied physical-optics projects.
// DXC lowers sqrt, round and ldexp through float32. Work on the two binary64 words
// without requiring 64-bit integer arithmetic. Halving the biased high word and
// restoring half the bias seeds Newton iteration within 7% for normal inputs.
// Vulkan and WGSL bound sin and cos only by an absolute 2^-11, so evaluate them from basic operations.
// Taylor coefficients for cos(theta) and sin(theta) on [-pi/4, pi/4].
// Omitted terms: cos theta^12 / 12! < 1.2e-10, sin theta^13 / 13! < 7e-12.
// pi / 2 minus its binary32 rounding HALF_PI.
// GLSL.std.450 does not admit double Atan2, Exp, Sin or Cos. Use short series after range reduction.
// Two half angles reduce atan's argument to at most tan(pi/16), so the omitted term is below 1e-17.
// Reduce a turn to [-pi/2, pi/2]. Through degree 25 the first omitted cosine term is below 1e-21.
// Reduce to half a natural log of two, then restore the binary exponent in two normal factors.
#include "math.slang"
Complex32 LudusComplexInit0(float luslParameter0, float luslParameter1)
{
    Complex32 value;
    value.Real = luslParameter0;
    value.Imaginary = luslParameter1;
    return value;
}
Complex64 LudusComplexInit1(double luslParameter0, double luslParameter1)
{
    Complex64 value;
    value.Real = luslParameter0;
    value.Imaginary = luslParameter1;
    return value;
}
void LudusComplexWrap2(inout int target)
{
    __target_switch
    {
    case metal:
        target = asint(asuint(target) + 1u);
        return;
    default:
        target = target + 1;
        return;
    }
}
int LudusComplexWrap3(int a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) + asuint(b));
    default:
        return a + b;
    }
}
int LudusComplexWrap4(int a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) * asuint(b));
    default:
        return a * b;
    }
}
void LudusComplexWrap5(inout int target)
{
    __target_switch
    {
    case metal:
        target = asint(asuint(target) - 1u);
        return;
    default:
        target = target - 1;
        return;
    }
}
int LudusComplexWrap6(int a, int b)
{
    __target_switch
    {
    case metal:
        return asint(asuint(a) - asuint(b));
    default:
        return a - b;
    }
}
#line 20 "complex.lusl"
struct Complex32
{
    float Real;
    float Imaginary;
};
#line 26 "complex.lusl"
Complex32 MakeComplex32(float real, float imaginary)
{
    Complex32 result = LudusComplexInit0(real, imaginary);
    return result;
}
#line 32 "complex.lusl"
Complex32 AddComplex32(Complex32 first, Complex32 second)
{
    return MakeComplex32(first.Real + second.Real, first.Imaginary + second.Imaginary);
}
#line 37 "complex.lusl"
Complex32 SubtractComplex32(Complex32 first, Complex32 second)
{
    return MakeComplex32(first.Real - second.Real, first.Imaginary - second.Imaginary);
}
#line 42 "complex.lusl"
Complex32 ScaleComplex32(Complex32 value, float factor)
{
    return MakeComplex32(value.Real * factor, value.Imaginary * factor);
}
#line 47 "complex.lusl"
Complex32 MultiplyComplex32(Complex32 first, Complex32 second)
{
    return MakeComplex32((first.Real * second.Real) - (first.Imaginary * second.Imaginary), (first.Real * second.Imaginary) + (first.Imaginary * second.Real));
}
#line 53 "complex.lusl"
Complex32 ConjugateComplex32(Complex32 value)
{
    return MakeComplex32(value.Real, -value.Imaginary);
}
#line 58 "complex.lusl"
float ComputeComplexSquaredMagnitude32(Complex32 value)
{
    return (value.Real * value.Real) + (value.Imaginary * value.Imaginary);
}
#line 63 "complex.lusl"
float ComputeComplexMagnitude32(Complex32 value)
{
    float scale = max(abs(value.Real), abs(value.Imaginary));
    if (scale == 0.0f)
    {
#line 67 "complex.lusl"
        return 0.0f;
    }
#line 68 "complex.lusl"
    Complex32 reduced = MakeComplex32(value.Real / scale, value.Imaginary / scale);
    return scale * sqrt(ComputeComplexSquaredMagnitude32(reduced));
}
#line 72 "complex.lusl"
Complex32 ComputeComplexSquareRoot32(Complex32 value)
{
    float scale = max(abs(value.Real), abs(value.Imaginary));
    if (scale == 0.0f)
    {
#line 76 "complex.lusl"
        return MakeComplex32(0.0f, 0.0f);
    }
#line 77 "complex.lusl"
    Complex32 reduced = MakeComplex32(value.Real / scale, value.Imaginary / scale);
    float major = sqrt(scale) * sqrt((sqrt(ComputeComplexSquaredMagnitude32(reduced)) + abs(reduced.Real)) / 2.0f);
    if (value.Real >= 0.0f)
    {
#line 80 "complex.lusl"
        return MakeComplex32(major, value.Imaginary / (2.0f * major));
    }
#line 81 "complex.lusl"
    return MakeComplex32(abs(value.Imaginary) / (2.0f * major), (value.Imaginary < 0.0f) ? (-major) : major);
}
#line 84 "complex.lusl"
Complex32 DivideComplex32(Complex32 numerator, Complex32 denominator)
{
    float scale = max(abs(denominator.Real), abs(denominator.Imaginary));
    Complex32 reduced = MakeComplex32(denominator.Real / scale, denominator.Imaginary / scale);
    float power = ComputeComplexSquaredMagnitude32(reduced);
    Complex32 scaled = numerator;
    if (scale >= 1.0f)
    {
#line 91 "complex.lusl"
        scaled = MakeComplex32(numerator.Real / scale, numerator.Imaginary / scale);
    }
#line 92 "complex.lusl"
    Complex32 factor = MakeComplex32(reduced.Real / power, (-reduced.Imaginary) / power);
    Complex32 result = MultiplyComplex32(scaled, factor);
    if (scale >= 1.0f)
    {
#line 95 "complex.lusl"
        return result;
    }
#line 96 "complex.lusl"
    return MakeComplex32(result.Real / scale, result.Imaginary / scale);
}
#line 100 "complex.lusl"
struct Complex64
{
    double Real;
    double Imaginary;
};
#line 106 "complex.lusl"
Complex64 MakeComplex64(double real, double imaginary)
{
    Complex64 result = LudusComplexInit1(real, imaginary);
    return result;
}
#line 112 "complex.lusl"
Complex64 AddComplex64(Complex64 first, Complex64 second)
{
    return MakeComplex64(first.Real + second.Real, first.Imaginary + second.Imaginary);
}
#line 117 "complex.lusl"
Complex64 SubtractComplex64(Complex64 first, Complex64 second)
{
    return MakeComplex64(first.Real - second.Real, first.Imaginary - second.Imaginary);
}
#line 122 "complex.lusl"
Complex64 ScaleComplex64(Complex64 value, double factor)
{
    return MakeComplex64(value.Real * factor, value.Imaginary * factor);
}
#line 127 "complex.lusl"
Complex64 MultiplyComplex64(Complex64 first, Complex64 second)
{
    return MakeComplex64((first.Real * second.Real) - (first.Imaginary * second.Imaginary), (first.Real * second.Imaginary) + (first.Imaginary * second.Real));
}
#line 133 "complex.lusl"
Complex64 ConjugateComplex64(Complex64 value)
{
    return MakeComplex64(value.Real, -value.Imaginary);
}
#line 138 "complex.lusl"
double ComputeComplexSquaredMagnitude64(Complex64 value)
{
    return (value.Real * value.Real) + (value.Imaginary * value.Imaginary);
}
#line 145 "complex.lusl"
static const uint COMPLEX_EXPONENT_SHIFT = 20u;
static const int COMPLEX_EXPONENT_BIAS = 1023;
static const int COMPLEX_ROOT_ITERATIONS = 5;
static const double COMPLEX_SUBNORMAL_ROOT_SCALE = 134217728.0l;
double ComputeComplexScalarRoot64(double value)
{
    if (value == 0.0l)
    {
#line 152 "complex.lusl"
        return 0.0l;
    }
#line 153 "complex.lusl"
    uint low;
    uint high;
    asuint(value, low, high);
    bool isSubnormal = (high >> COMPLEX_EXPONENT_SHIFT) == 0u;
    if (isSubnormal == true)
    {
        value *= COMPLEX_SUBNORMAL_ROOT_SCALE * COMPLEX_SUBNORMAL_ROOT_SCALE;
        asuint(value, low, high);
    }
    uint unit = 1072693248u;
    double root = asdouble(0u, (high + unit) >> 1u);
    for (int i = 0; i < COMPLEX_ROOT_ITERATIONS; LudusComplexWrap2(i))
    {
#line 165 "complex.lusl"
        root = 0.5l * (root + (value / root));
    }
#line 166 "complex.lusl"
    return (isSubnormal == true) ? (root / COMPLEX_SUBNORMAL_ROOT_SCALE) : root;
}
#line 169 "complex.lusl"
int RoundComplexReduction64(double value)
{
    return int((value < 0.0l) ? (value - 0.5l) : (value + 0.5l));
}
#line 175 "complex.lusl"
double ComputeComplexMagnitude64(Complex64 value)
{
    double scale = max(abs(value.Real), abs(value.Imaginary));
    if (scale == 0.0l)
    {
#line 179 "complex.lusl"
        return 0.0l;
    }
#line 180 "complex.lusl"
    Complex64 reduced = MakeComplex64(value.Real / scale, value.Imaginary / scale);
    return scale * ComputeComplexScalarRoot64(ComputeComplexSquaredMagnitude64(reduced));
}
#line 184 "complex.lusl"
Complex64 ComputeComplexSquareRoot64(Complex64 value)
{
    double scale = max(abs(value.Real), abs(value.Imaginary));
    if (scale == 0.0l)
    {
#line 188 "complex.lusl"
        return MakeComplex64(0.0l, 0.0l);
    }
#line 189 "complex.lusl"
    Complex64 reduced = MakeComplex64(value.Real / scale, value.Imaginary / scale);
    double magnitude = ComputeComplexScalarRoot64(ComputeComplexSquaredMagnitude64(reduced));
    double major = ComputeComplexScalarRoot64(scale) * ComputeComplexScalarRoot64((magnitude + abs(reduced.Real)) / 2.0l);
    if (value.Real >= 0.0l)
    {
#line 193 "complex.lusl"
        return MakeComplex64(major, value.Imaginary / (2.0l * major));
    }
#line 194 "complex.lusl"
    return MakeComplex64(abs(value.Imaginary) / (2.0l * major), (value.Imaginary < 0.0l) ? (-major) : major);
}
#line 197 "complex.lusl"
Complex64 DivideComplex64(Complex64 numerator, Complex64 denominator)
{
    double scale = max(abs(denominator.Real), abs(denominator.Imaginary));
    Complex64 reduced = MakeComplex64(denominator.Real / scale, denominator.Imaginary / scale);
    double power = ComputeComplexSquaredMagnitude64(reduced);
    Complex64 scaled = numerator;
    if (scale >= 1.0l)
    {
#line 204 "complex.lusl"
        scaled = MakeComplex64(numerator.Real / scale, numerator.Imaginary / scale);
    }
#line 205 "complex.lusl"
    Complex64 factor = MakeComplex64(reduced.Real / power, (-reduced.Imaginary) / power);
    Complex64 result = MultiplyComplex64(scaled, factor);
    if (scale >= 1.0l)
    {
#line 208 "complex.lusl"
        return result;
    }
#line 209 "complex.lusl"
    return MakeComplex64(result.Real / scale, result.Imaginary / scale);
}
#line 213 "complex.lusl"
float ComputeComplexPhase32(Complex32 value)
{
    if (value.Imaginary == 0.0f)
    {
#line 216 "complex.lusl"
        return (value.Real < 0.0f) ? PI : 0.0f;
    }
#line 217 "complex.lusl"
    if (value.Real == 0.0f)
    {
#line 218 "complex.lusl"
        return (value.Imaginary < 0.0f) ? (-HALF_PI) : HALF_PI;
    }
#line 219 "complex.lusl"
    return atan2(value.Imaginary, value.Real);
}
#line 224 "complex.lusl"
static const float COMPLEX_COS_TERM_2 = (-1.0f) / 2.0f;
static const float COMPLEX_COS_TERM_4 = 1.0f / 24.0f;
static const float COMPLEX_COS_TERM_6 = (-1.0f) / 720.0f;
static const float COMPLEX_COS_TERM_8 = 1.0f / 40320.0f;
static const float COMPLEX_COS_TERM_10 = (-1.0f) / 3628800.0f;
static const float COMPLEX_SIN_TERM_3 = (-1.0f) / 6.0f;
static const float COMPLEX_SIN_TERM_5 = 1.0f / 120.0f;
static const float COMPLEX_SIN_TERM_7 = (-1.0f) / 5040.0f;
static const float COMPLEX_SIN_TERM_9 = 1.0f / 362880.0f;
static const float COMPLEX_SIN_TERM_11 = (-1.0f) / 39916800.0f;
static const uint COMPLEX_QUADRANT_MASK = 3u;
#line 237 "complex.lusl"
Complex32 EvaluateQuadrantPhasor32(float quarterTurns, float angle)
{
    float square = angle * angle;
    float cosinePolynomial = fma(fma(fma(fma(COMPLEX_COS_TERM_10, square, COMPLEX_COS_TERM_8), square, COMPLEX_COS_TERM_6), square, COMPLEX_COS_TERM_4), square, COMPLEX_COS_TERM_2);
#line 246 "complex.lusl"
    float cosine = fma(cosinePolynomial, square, 1.0f);
    float sinePolynomial = fma(fma(fma(fma(COMPLEX_SIN_TERM_11, square, COMPLEX_SIN_TERM_9), square, COMPLEX_SIN_TERM_7), square, COMPLEX_SIN_TERM_5), square, COMPLEX_SIN_TERM_3);
#line 253 "complex.lusl"
    float sine = fma(sinePolynomial * square, angle, angle);
    uint quadrant = uint(int(quarterTurns)) & COMPLEX_QUADRANT_MASK;
    if (quadrant == 0u)
    {
#line 256 "complex.lusl"
        return MakeComplex32(cosine, sine);
    }
#line 257 "complex.lusl"
    if (quadrant == 1u)
    {
#line 258 "complex.lusl"
        return MakeComplex32(-sine, cosine);
    }
#line 259 "complex.lusl"
    if (quadrant == 2u)
    {
#line 260 "complex.lusl"
        return MakeComplex32(-cosine, -sine);
    }
#line 261 "complex.lusl"
    return MakeComplex32(sine, -cosine);
}
#line 265 "complex.lusl"
static const float COMPLEX_HALF_PI_LOW = -4.371138828673793e-08f;
#line 268 "complex.lusl"
Complex32 MakeComplexPolar32(float radius, float phase)
{
    float quarterTurns = round(phase / HALF_PI);
    float angle = phase - (quarterTurns * HALF_PI);
    angle -= quarterTurns * COMPLEX_HALF_PI_LOW;
    return ScaleComplex32(EvaluateQuadrantPhasor32(quarterTurns, angle), radius);
}
#line 276 "complex.lusl"
Complex32 ComputeComplexExponential32(Complex32 value)
{
    return MakeComplexPolar32(exp(value.Real), value.Imaginary);
}
#line 283 "complex.lusl"
static const int COMPLEX_ATAN_TERMS = 12;
static const int COMPLEX_HALF_ANGLES = 2;
static const double COMPLEX_ANGLE_MULTIPLIER = 4.0l;
#line 287 "complex.lusl"
double ComputeComplexPhase64(Complex64 value)
{
    if (value.Imaginary == 0.0l)
    {
#line 290 "complex.lusl"
        return (value.Real < 0.0l) ? PI_F64 : 0.0l;
    }
#line 291 "complex.lusl"
    double x = abs(value.Real);
    double y = abs(value.Imaginary);
    double ratio = min(x, y) / max(x, y);
    for (int i = 0; i < COMPLEX_HALF_ANGLES; LudusComplexWrap2(i))
    {
#line 295 "complex.lusl"
        ratio = ratio / (1.0l + ComputeComplexScalarRoot64(1.0l + (ratio * ratio)));
    }
#line 296 "complex.lusl"
    double term = ratio;
    double angle = term;
    for (int i = 1; i < COMPLEX_ATAN_TERMS; LudusComplexWrap2(i))
    {
        term *= (-ratio) * ratio;
        angle += term / double(LudusComplexWrap3(LudusComplexWrap4(2, i), 1));
    }
    angle *= COMPLEX_ANGLE_MULTIPLIER;
    if (y > x)
    {
#line 305 "complex.lusl"
        angle = HALF_PI_F64 - angle;
    }
#line 306 "complex.lusl"
    if (value.Real < 0.0l)
    {
#line 307 "complex.lusl"
        angle = PI_F64 - angle;
    }
#line 308 "complex.lusl"
    return (value.Imaginary < 0.0l) ? (-angle) : angle;
}
#line 311 "complex.lusl"
static const int COMPLEX_CIRCULAR_TERMS = 13;
#line 313 "complex.lusl"
Complex64 MakeComplexPolar64(double radius, double phase)
{
    double angle = phase - (double(RoundComplexReduction64(phase * INV_TAU_F64)) * TAU_F64);
    bool isReflected = abs(angle) > HALF_PI_F64;
    if (isReflected == true)
    {
#line 318 "complex.lusl"
        angle = ((angle < 0.0l) ? (-PI_F64) : PI_F64) - angle;
    }
#line 319 "complex.lusl"
    double cosine = 1.0l;
    double sine = angle;
    double cosineTerm = cosine;
    double sineTerm = sine;
    for (int i = 1; i < COMPLEX_CIRCULAR_TERMS; LudusComplexWrap2(i))
    {
        double order = double(LudusComplexWrap4(2, i));
        cosineTerm *= ((-angle) * angle) / (order * (order - 1.0l));
        sineTerm *= ((-angle) * angle) / (order * (order + 1.0l));
        cosine += cosineTerm;
        sine += sineTerm;
    }
    return MakeComplex64(radius * ((isReflected == true) ? (-cosine) : cosine), radius * sine);
}
#line 334 "complex.lusl"
static const int COMPLEX_EXPONENTIAL_TERMS = 15;
#line 336 "complex.lusl"
Complex64 ComputeComplexExponential64(Complex64 value)
{
    int exponent = RoundComplexReduction64(value.Real / LN_2_F64);
    double reduced = value.Real - (double(exponent) * LN_2_F64);
    double radius = 1.0l;
    for (int i = COMPLEX_EXPONENTIAL_TERMS; i > 0; LudusComplexWrap5(i))
    {
#line 342 "complex.lusl"
        radius = 1.0l + ((reduced * radius) / double(i));
    }
#line 343 "complex.lusl"
    int halfExponent = exponent / 2;
    double first = asdouble(0u, uint(LudusComplexWrap3(halfExponent, COMPLEX_EXPONENT_BIAS)) << COMPLEX_EXPONENT_SHIFT);
    double second = asdouble(0u, uint(LudusComplexWrap3(LudusComplexWrap6(exponent, halfExponent), COMPLEX_EXPONENT_BIAS)) << COMPLEX_EXPONENT_SHIFT);
    return MakeComplexPolar64((radius * first) * second, value.Imaginary);
}
// clang-format on
