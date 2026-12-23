// Generated from complex.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Cartesian values, real component first. Arithmetic assumes finite inputs and representable results.
// Width-qualified names coexist with the Complex helpers in previously copied physical-optics projects.
// GLSL.std.450 does not admit double Atan2, Exp, Sin or Cos. Use short series after range reduction.
// Two half angles reduce atan's argument to at most tan(pi/16), so the omitted term is below 1e-17.
// Reduce a turn to [-pi/2, pi/2]. Through degree 25 the first omitted cosine term is below 1e-21.
// Reduce to half a natural log of two, then restore the binary exponent with ldexp.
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
#line 19 "complex.lusl"
struct Complex32
{
    float Real;
    float Imaginary;
};
#line 25 "complex.lusl"
Complex32 MakeComplex32(float real, float imaginary)
{
    Complex32 result = LudusComplexInit0(real, imaginary);
    return result;
}
#line 31 "complex.lusl"
Complex32 AddComplex32(Complex32 first, Complex32 second)
{
    return MakeComplex32(first.Real + second.Real, first.Imaginary + second.Imaginary);
}
#line 36 "complex.lusl"
Complex32 SubtractComplex32(Complex32 first, Complex32 second)
{
    return MakeComplex32(first.Real - second.Real, first.Imaginary - second.Imaginary);
}
#line 41 "complex.lusl"
Complex32 ScaleComplex32(Complex32 value, float factor)
{
    return MakeComplex32(value.Real * factor, value.Imaginary * factor);
}
#line 46 "complex.lusl"
Complex32 MultiplyComplex32(Complex32 first, Complex32 second)
{
    return MakeComplex32((first.Real * second.Real) - (first.Imaginary * second.Imaginary), (first.Real * second.Imaginary) + (first.Imaginary * second.Real));
}
#line 52 "complex.lusl"
Complex32 ConjugateComplex32(Complex32 value)
{
    return MakeComplex32(value.Real, -value.Imaginary);
}
#line 57 "complex.lusl"
float ComputeComplexSquaredMagnitude32(Complex32 value)
{
    return (value.Real * value.Real) + (value.Imaginary * value.Imaginary);
}
#line 62 "complex.lusl"
float ComputeComplexMagnitude32(Complex32 value)
{
    float scale = max(abs(value.Real), abs(value.Imaginary));
    if (scale == 0.0f)
    {
#line 66 "complex.lusl"
        return 0.0f;
    }
#line 67 "complex.lusl"
    Complex32 reduced = MakeComplex32(value.Real / scale, value.Imaginary / scale);
    return scale * sqrt(ComputeComplexSquaredMagnitude32(reduced));
}
#line 71 "complex.lusl"
Complex32 ComputeComplexSquareRoot32(Complex32 value)
{
    float scale = max(abs(value.Real), abs(value.Imaginary));
    if (scale == 0.0f)
    {
#line 75 "complex.lusl"
        return MakeComplex32(0.0f, 0.0f);
    }
#line 76 "complex.lusl"
    Complex32 reduced = MakeComplex32(value.Real / scale, value.Imaginary / scale);
    float major = sqrt(scale) * sqrt((sqrt(ComputeComplexSquaredMagnitude32(reduced)) + abs(reduced.Real)) / 2.0f);
    if (value.Real >= 0.0f)
    {
#line 79 "complex.lusl"
        return MakeComplex32(major, value.Imaginary / (2.0f * major));
    }
#line 80 "complex.lusl"
    return MakeComplex32(abs(value.Imaginary) / (2.0f * major), (value.Imaginary < 0.0f) ? (-major) : major);
}
#line 83 "complex.lusl"
Complex32 DivideComplex32(Complex32 numerator, Complex32 denominator)
{
    float scale = max(abs(denominator.Real), abs(denominator.Imaginary));
    Complex32 reduced = MakeComplex32(denominator.Real / scale, denominator.Imaginary / scale);
    float power = ComputeComplexSquaredMagnitude32(reduced);
    Complex32 scaled = numerator;
    if (scale >= 1.0f)
    {
#line 90 "complex.lusl"
        scaled = MakeComplex32(numerator.Real / scale, numerator.Imaginary / scale);
    }
#line 91 "complex.lusl"
    Complex32 factor = MakeComplex32(reduced.Real / power, (-reduced.Imaginary) / power);
    Complex32 result = MultiplyComplex32(scaled, factor);
    if (scale >= 1.0f)
    {
#line 94 "complex.lusl"
        return result;
    }
#line 95 "complex.lusl"
    return MakeComplex32(result.Real / scale, result.Imaginary / scale);
}
#line 99 "complex.lusl"
struct Complex64
{
    double Real;
    double Imaginary;
};
#line 105 "complex.lusl"
Complex64 MakeComplex64(double real, double imaginary)
{
    Complex64 result = LudusComplexInit1(real, imaginary);
    return result;
}
#line 111 "complex.lusl"
Complex64 AddComplex64(Complex64 first, Complex64 second)
{
    return MakeComplex64(first.Real + second.Real, first.Imaginary + second.Imaginary);
}
#line 116 "complex.lusl"
Complex64 SubtractComplex64(Complex64 first, Complex64 second)
{
    return MakeComplex64(first.Real - second.Real, first.Imaginary - second.Imaginary);
}
#line 121 "complex.lusl"
Complex64 ScaleComplex64(Complex64 value, double factor)
{
    return MakeComplex64(value.Real * factor, value.Imaginary * factor);
}
#line 126 "complex.lusl"
Complex64 MultiplyComplex64(Complex64 first, Complex64 second)
{
    return MakeComplex64((first.Real * second.Real) - (first.Imaginary * second.Imaginary), (first.Real * second.Imaginary) + (first.Imaginary * second.Real));
}
#line 132 "complex.lusl"
Complex64 ConjugateComplex64(Complex64 value)
{
    return MakeComplex64(value.Real, -value.Imaginary);
}
#line 137 "complex.lusl"
double ComputeComplexSquaredMagnitude64(Complex64 value)
{
    return (value.Real * value.Real) + (value.Imaginary * value.Imaginary);
}
#line 142 "complex.lusl"
double ComputeComplexMagnitude64(Complex64 value)
{
    double scale = max(abs(value.Real), abs(value.Imaginary));
    if (scale == 0.0l)
    {
#line 146 "complex.lusl"
        return 0.0l;
    }
#line 147 "complex.lusl"
    Complex64 reduced = MakeComplex64(value.Real / scale, value.Imaginary / scale);
    return scale * sqrt(ComputeComplexSquaredMagnitude64(reduced));
}
#line 151 "complex.lusl"
Complex64 ComputeComplexSquareRoot64(Complex64 value)
{
    double scale = max(abs(value.Real), abs(value.Imaginary));
    if (scale == 0.0l)
    {
#line 155 "complex.lusl"
        return MakeComplex64(0.0l, 0.0l);
    }
#line 156 "complex.lusl"
    Complex64 reduced = MakeComplex64(value.Real / scale, value.Imaginary / scale);
    double major = sqrt(scale) * sqrt((sqrt(ComputeComplexSquaredMagnitude64(reduced)) + abs(reduced.Real)) / 2.0l);
    if (value.Real >= 0.0l)
    {
#line 159 "complex.lusl"
        return MakeComplex64(major, value.Imaginary / (2.0l * major));
    }
#line 160 "complex.lusl"
    return MakeComplex64(abs(value.Imaginary) / (2.0l * major), (value.Imaginary < 0.0l) ? (-major) : major);
}
#line 163 "complex.lusl"
Complex64 DivideComplex64(Complex64 numerator, Complex64 denominator)
{
    double scale = max(abs(denominator.Real), abs(denominator.Imaginary));
    Complex64 reduced = MakeComplex64(denominator.Real / scale, denominator.Imaginary / scale);
    double power = ComputeComplexSquaredMagnitude64(reduced);
    Complex64 scaled = numerator;
    if (scale >= 1.0l)
    {
#line 170 "complex.lusl"
        scaled = MakeComplex64(numerator.Real / scale, numerator.Imaginary / scale);
    }
#line 171 "complex.lusl"
    Complex64 factor = MakeComplex64(reduced.Real / power, (-reduced.Imaginary) / power);
    Complex64 result = MultiplyComplex64(scaled, factor);
    if (scale >= 1.0l)
    {
#line 174 "complex.lusl"
        return result;
    }
#line 175 "complex.lusl"
    return MakeComplex64(result.Real / scale, result.Imaginary / scale);
}
#line 179 "complex.lusl"
float ComputeComplexPhase32(Complex32 value)
{
    if (value.Imaginary == 0.0f)
    {
#line 182 "complex.lusl"
        return (value.Real < 0.0f) ? PI : 0.0f;
    }
#line 183 "complex.lusl"
    if (value.Real == 0.0f)
    {
#line 184 "complex.lusl"
        return (value.Imaginary < 0.0f) ? (-HALF_PI) : HALF_PI;
    }
#line 185 "complex.lusl"
    return atan2(value.Imaginary, value.Real);
}
#line 188 "complex.lusl"
Complex32 MakeComplexPolar32(float radius, float phase)
{
    return MakeComplex32(radius * cos(phase), radius * sin(phase));
}
#line 193 "complex.lusl"
Complex32 ComputeComplexExponential32(Complex32 value)
{
    return MakeComplexPolar32(exp(value.Real), value.Imaginary);
}
#line 200 "complex.lusl"
static const int COMPLEX_ATAN_TERMS = 12;
static const int COMPLEX_HALF_ANGLES = 2;
static const double COMPLEX_ANGLE_MULTIPLIER = 4.0l;
#line 204 "complex.lusl"
double ComputeComplexPhase64(Complex64 value)
{
    if (value.Imaginary == 0.0l)
    {
#line 207 "complex.lusl"
        return (value.Real < 0.0l) ? PI_F64 : 0.0l;
    }
#line 208 "complex.lusl"
    double x = abs(value.Real);
    double y = abs(value.Imaginary);
    double ratio = min(x, y) / max(x, y);
    for (int i = 0; i < COMPLEX_HALF_ANGLES; LudusComplexWrap2(i))
    {
#line 212 "complex.lusl"
        ratio = ratio / (1.0l + sqrt(1.0l + (ratio * ratio)));
    }
#line 213 "complex.lusl"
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
#line 222 "complex.lusl"
        angle = HALF_PI_F64 - angle;
    }
#line 223 "complex.lusl"
    if (value.Real < 0.0l)
    {
#line 224 "complex.lusl"
        angle = PI_F64 - angle;
    }
#line 225 "complex.lusl"
    return (value.Imaginary < 0.0l) ? (-angle) : angle;
}
#line 228 "complex.lusl"
static const int COMPLEX_CIRCULAR_TERMS = 13;
#line 230 "complex.lusl"
Complex64 MakeComplexPolar64(double radius, double phase)
{
    double angle = phase - (round(phase * INV_TAU_F64) * TAU_F64);
    bool isReflected = abs(angle) > HALF_PI_F64;
    if (isReflected == true)
    {
#line 235 "complex.lusl"
        angle = ((angle < 0.0l) ? (-PI_F64) : PI_F64) - angle;
    }
#line 236 "complex.lusl"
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
#line 251 "complex.lusl"
static const int COMPLEX_EXPONENTIAL_TERMS = 15;
#line 253 "complex.lusl"
Complex64 ComputeComplexExponential64(Complex64 value)
{
    double exponent = round(value.Real / LN_2_F64);
    double reduced = value.Real - (exponent * LN_2_F64);
    double radius = 1.0l;
    for (int i = COMPLEX_EXPONENTIAL_TERMS; i > 0; LudusComplexWrap5(i))
    {
#line 259 "complex.lusl"
        radius = 1.0l + ((reduced * radius) / double(i));
    }
#line 260 "complex.lusl"
    return MakeComplexPolar64(ldexp(radius, int(exponent)), value.Imaginary);
}
// clang-format on
