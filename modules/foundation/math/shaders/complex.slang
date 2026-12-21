#pragma once
#include "math.slang"

// Cartesian values, real component first. Arithmetic assumes finite inputs and representable results.
// Width-qualified names coexist with the Complex helpers in previously copied physical-optics projects.

/// Real and imaginary components of equal precision.
struct Complex32
{
    float Real;
    float Imaginary;
};
/// Construct a Cartesian value.
Complex32 MakeComplex32(float real, float imaginary)
{
    Complex32 result = {real, imaginary};
    return result;
}
/// Sum in Cartesian coordinates.
Complex32 AddComplex32(Complex32 first, Complex32 second)
{
    return MakeComplex32(first.Real + second.Real, first.Imaginary + second.Imaginary);
}
/// First minus second.
Complex32 SubtractComplex32(Complex32 first, Complex32 second)
{
    return MakeComplex32(first.Real - second.Real, first.Imaginary - second.Imaginary);
}
/// Scale both components by a real factor.
Complex32 ScaleComplex32(Complex32 value, float factor)
{
    return MakeComplex32(value.Real * factor, value.Imaginary * factor);
}
/// Product without conjugation.
Complex32 MultiplyComplex32(Complex32 first, Complex32 second)
{
    return MakeComplex32(first.Real * second.Real - first.Imaginary * second.Imaginary,
                         first.Real * second.Imaginary + first.Imaginary * second.Real);
}
/// Reflect across the real axis.
Complex32 ConjugateComplex32(Complex32 value)
{
    return MakeComplex32(value.Real, -value.Imaginary);
}
/// Squared modulus. The squared result must fit.
float ComputeComplexSquaredMagnitude32(Complex32 value)
{
    return value.Real * value.Real + value.Imaginary * value.Imaginary;
}
/// Scaled Euclidean modulus.
float ComputeComplexMagnitude32(Complex32 value)
{
    float scale = max(abs(value.Real), abs(value.Imaginary));
    if (scale == 0)
        return 0;
    Complex32 reduced = MakeComplex32(value.Real / scale, value.Imaginary / scale);
    return scale * sqrt(ComputeComplexSquaredMagnitude32(reduced));
}
/// Principal square root. Both signs of zero on the negative axis select positive imaginary.
Complex32 ComputeComplexSquareRoot32(Complex32 value)
{
    float scale = max(abs(value.Real), abs(value.Imaginary));
    if (scale == 0)
        return MakeComplex32(0, 0);
    Complex32 reduced = MakeComplex32(value.Real / scale, value.Imaginary / scale);
    float major = sqrt(scale) * sqrt((sqrt(ComputeComplexSquaredMagnitude32(reduced)) + abs(reduced.Real)) / 2);
    if (value.Real >= 0)
        return MakeComplex32(major, value.Imaginary / (2 * major));
    return MakeComplex32(abs(value.Imaginary) / (2 * major), value.Imaginary < 0 ? -major : major);
}
/// Quotient for a nonzero denominator. Normalize before squaring, as in complex.hpp.
Complex32 DivideComplex32(Complex32 numerator, Complex32 denominator)
{
    float scale = max(abs(denominator.Real), abs(denominator.Imaginary));
    Complex32 reduced = MakeComplex32(denominator.Real / scale, denominator.Imaginary / scale);
    float power = ComputeComplexSquaredMagnitude32(reduced);
    Complex32 scaled = numerator;
    if (scale >= 1)
        scaled = MakeComplex32(numerator.Real / scale, numerator.Imaginary / scale);
    Complex32 factor = MakeComplex32(reduced.Real / power, -reduced.Imaginary / power);
    Complex32 result = MultiplyComplex32(scaled, factor);
    if (scale >= 1)
        return result;
    return MakeComplex32(result.Real / scale, result.Imaginary / scale);
}

/// Real and imaginary components of equal precision.
struct Complex64
{
    double Real;
    double Imaginary;
};
/// Construct a Cartesian value.
Complex64 MakeComplex64(double real, double imaginary)
{
    Complex64 result = {real, imaginary};
    return result;
}
/// Sum in Cartesian coordinates.
Complex64 AddComplex64(Complex64 first, Complex64 second)
{
    return MakeComplex64(first.Real + second.Real, first.Imaginary + second.Imaginary);
}
/// First minus second.
Complex64 SubtractComplex64(Complex64 first, Complex64 second)
{
    return MakeComplex64(first.Real - second.Real, first.Imaginary - second.Imaginary);
}
/// Scale both components by a real factor.
Complex64 ScaleComplex64(Complex64 value, double factor)
{
    return MakeComplex64(value.Real * factor, value.Imaginary * factor);
}
/// Product without conjugation.
Complex64 MultiplyComplex64(Complex64 first, Complex64 second)
{
    return MakeComplex64(first.Real * second.Real - first.Imaginary * second.Imaginary,
                         first.Real * second.Imaginary + first.Imaginary * second.Real);
}
/// Reflect across the real axis.
Complex64 ConjugateComplex64(Complex64 value)
{
    return MakeComplex64(value.Real, -value.Imaginary);
}
/// Squared modulus. The squared result must fit.
double ComputeComplexSquaredMagnitude64(Complex64 value)
{
    return value.Real * value.Real + value.Imaginary * value.Imaginary;
}
/// Scaled Euclidean modulus.
double ComputeComplexMagnitude64(Complex64 value)
{
    double scale = max(abs(value.Real), abs(value.Imaginary));
    if (scale == 0)
        return 0;
    Complex64 reduced = MakeComplex64(value.Real / scale, value.Imaginary / scale);
    return scale * sqrt(ComputeComplexSquaredMagnitude64(reduced));
}
/// Principal square root. Both signs of zero on the negative axis select positive imaginary.
Complex64 ComputeComplexSquareRoot64(Complex64 value)
{
    double scale = max(abs(value.Real), abs(value.Imaginary));
    if (scale == 0)
        return MakeComplex64(0, 0);
    Complex64 reduced = MakeComplex64(value.Real / scale, value.Imaginary / scale);
    double major = sqrt(scale) * sqrt((sqrt(ComputeComplexSquaredMagnitude64(reduced)) + abs(reduced.Real)) / 2);
    if (value.Real >= 0)
        return MakeComplex64(major, value.Imaginary / (2 * major));
    return MakeComplex64(abs(value.Imaginary) / (2 * major), value.Imaginary < 0 ? -major : major);
}
/// Quotient for a nonzero denominator. Normalize before squaring, as in complex.hpp.
Complex64 DivideComplex64(Complex64 numerator, Complex64 denominator)
{
    double scale = max(abs(denominator.Real), abs(denominator.Imaginary));
    Complex64 reduced = MakeComplex64(denominator.Real / scale, denominator.Imaginary / scale);
    double power = ComputeComplexSquaredMagnitude64(reduced);
    Complex64 scaled = numerator;
    if (scale >= 1)
        scaled = MakeComplex64(numerator.Real / scale, numerator.Imaginary / scale);
    Complex64 factor = MakeComplex64(reduced.Real / power, -reduced.Imaginary / power);
    Complex64 result = MultiplyComplex64(scaled, factor);
    if (scale >= 1)
        return result;
    return MakeComplex64(result.Real / scale, result.Imaginary / scale);
}

/// Argument in radians, zero at the origin and positive pi on the negative axis.
float ComputeComplexPhase32(Complex32 value)
{
    if (value.Imaginary == 0)
        return value.Real < 0 ? PI : 0;
    if (value.Real == 0)
        return value.Imaginary < 0 ? -HALF_PI : HALF_PI;
    return atan2(value.Imaginary, value.Real);
}
/// Nonnegative radius and phase in radians.
Complex32 MakeComplexPolar32(float radius, float phase)
{
    return MakeComplex32(radius * cos(phase), radius * sin(phase));
}
/// Natural exponential, with imaginary argument in radians.
Complex32 ComputeComplexExponential32(Complex32 value)
{
    return MakeComplexPolar32(exp(value.Real), value.Imaginary);
}

// GLSL.std.450 does not admit double Atan2, Exp, Sin or Cos. Use short series after range reduction.
// Two half angles reduce atan's argument to at most tan(pi/16), so the omitted term is below 1e-17.
static const int COMPLEX_ATAN_TERMS = 12;
static const int COMPLEX_HALF_ANGLES = 2;
static const double COMPLEX_ANGLE_MULTIPLIER = 4.0l;
/// Argument in radians, zero at the origin and positive pi on the negative axis. Requires native FP64.
double ComputeComplexPhase64(Complex64 value)
{
    if (value.Imaginary == 0)
        return value.Real < 0 ? PI_F64 : 0.0l;
    double x = abs(value.Real);
    double y = abs(value.Imaginary);
    double ratio = min(x, y) / max(x, y);
    for (int i = 0; i < COMPLEX_HALF_ANGLES; ++i)
        ratio = ratio / (1.0l + sqrt(1.0l + ratio * ratio));
    double term = ratio;
    double angle = term;
    for (int i = 1; i < COMPLEX_ATAN_TERMS; ++i)
    {
        term *= -ratio * ratio;
        angle += term / double(2 * i + 1);
    }
    angle *= COMPLEX_ANGLE_MULTIPLIER;
    if (y > x)
        angle = HALF_PI_F64 - angle;
    if (value.Real < 0)
        angle = PI_F64 - angle;
    return value.Imaginary < 0 ? -angle : angle;
}
// Reduce a turn to [-pi/2, pi/2]. Through degree 25 the first omitted cosine term is below 1e-21.
static const int COMPLEX_CIRCULAR_TERMS = 13;
/// Nonnegative radius and phase in radians. Requires native FP64. Reduce long paths before calling.
Complex64 MakeComplexPolar64(double radius, double phase)
{
    double angle = phase - round(phase * INV_TAU_F64) * TAU_F64;
    bool isReflected = abs(angle) > HALF_PI_F64;
    if (isReflected == true)
        angle = (angle < 0 ? -PI_F64 : PI_F64) - angle;
    double cosine = 1.0l;
    double sine = angle;
    double cosineTerm = cosine;
    double sineTerm = sine;
    for (int i = 1; i < COMPLEX_CIRCULAR_TERMS; ++i)
    {
        double order = double(2 * i);
        cosineTerm *= -angle * angle / (order * (order - 1.0l));
        sineTerm *= -angle * angle / (order * (order + 1.0l));
        cosine += cosineTerm;
        sine += sineTerm;
    }
    return MakeComplex64(radius * (isReflected == true ? -cosine : cosine), radius * sine);
}
// Reduce to half a natural log of two, then restore the binary exponent with ldexp.
static const int COMPLEX_EXPONENTIAL_TERMS = 15;
/// Natural exponential for representable normal exp(real), with imaginary argument in radians. Requires native FP64.
Complex64 ComputeComplexExponential64(Complex64 value)
{
    double exponent = round(value.Real / LN_2_F64);
    double reduced = value.Real - exponent * LN_2_F64;
    double radius = 1.0l;
    for (int i = COMPLEX_EXPONENTIAL_TERMS; i > 0; --i)
        radius = 1.0l + reduced * radius / double(i);
    return MakeComplexPolar64(ldexp(radius, int(exponent)), value.Imaginary);
}
