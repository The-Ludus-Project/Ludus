#pragma once
#include <ludus/foundation/base/core.h>

#include "../shaders/spectral_sensor_layout.h"
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

// Binary64 references for the birefringent plate of polarimetric wave tracing (issue #2960;
// polarimetric-wave-tracing.md, "Birefringent plate"). They share no code with ComputeWavePlateRetardance or
// ApplyWaveBirefringentPlate (wave_polarization.cpp):
// - The extraordinary normal mode is found by bisection on the uniaxial dispersion relation, not by its closed form.
// - The polariscope (unpolarized light, a linear polarizer, the plate and a linear analyzer) is evaluated with Jones
//   vectors, not Stokes covectors.
// - Dense quadrature integrates each wavelength's Jones intensity by the composite Simpson rule.
//
// Thanks to Shlomi Steinberg, "Analytic Spectral Integration of Birefringence-Induced Iridescence", Computer Graphics
// Forum 38(4) (EGSR 2019),
// https://ssteinberg.xyz/analytic_spectral_integration_of_birefringence_induced_iridescence.pdf Section 5.1 reduces a
// band's spectral integral of the plate's interference to S(cos(k Delta P); L), the band's integral of the cosine of
// the optical path difference's phase (its Eqs. (19) and (24) to (26); the order-0 term H_0 alone here). The paper
// tabulates that integral over the optical path difference for curve-fitted colour-matching functions.
// IntegrateReferenceBandCosine evaluates it in closed form instead: every detector function here is a sum of piecewise
// Gaussian lobes in wavelength (Chris Wyman, Peter-Pike Sloan and Peter Shirley, "Simple Analytic Approximations to the
// CIE XYZ Color Matching Functions", JCGT 2(2), 2013, https://jcgt.org/published/0002/02/01/ , as
// spectral_sensor_layout.h declares the CIE 1931 observer). On each half lobe the phase 2 pi Gamma / lambda is expanded
// to fourth order about the lobe's mean; the quadratic part is integrated exactly through the Faddeeva function, and
// the cubic and quartic parts through the half-line Gaussian moments, to first order plus the cubic part's square. The
// Faddeeva function is its Taylor series near the origin and Laplace's continued fraction beyond (Walter Gautschi,
// "Efficient Computation of the Complex Error Function", SIAM Journal on Numerical Analysis 7(1), 187-198, 1970,
// https://doi.org/10.1137/0707012 , Eqs. (2) and (3)).
namespace birefringent_plate_test
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;

/// A binary64 complex number.
struct Complex final
{
    float64 Real = 0;
    float64 Imaginary = 0;
};
inline Complex Add(Complex first, Complex second) noexcept
{
    return {first.Real + second.Real, first.Imaginary + second.Imaginary};
}
inline Complex Subtract(Complex first, Complex second) noexcept
{
    return {first.Real - second.Real, first.Imaginary - second.Imaginary};
}
inline Complex Scale(Complex value, float64 factor) noexcept
{
    return {value.Real * factor, value.Imaginary * factor};
}
inline Complex Multiply(Complex first, Complex second) noexcept
{
    return {first.Real * second.Real - first.Imaginary * second.Imaginary,
            first.Real * second.Imaginary + first.Imaginary * second.Real};
}
inline Complex Divide(Complex numerator, Complex denominator) noexcept
{
    const float64 squared = denominator.Real * denominator.Real + denominator.Imaginary * denominator.Imaginary;
    return Scale(Multiply(numerator, {denominator.Real, -denominator.Imaginary}), 1 / squared);
}
inline float64 GetMagnitude(Complex value) noexcept
{
    return math::Sqrt(value.Real * value.Real + value.Imaginary * value.Imaginary);
}
/// exp(value).
inline Complex Exponentiate(Complex value) noexcept
{
    const float64 magnitude = math::Exp(value.Real);
    return {magnitude * math::Cos(value.Imaginary), magnitude * math::Sin(value.Imaginary)};
}
/// The square root whose real part is nonnegative.
inline Complex ComputeSquareRoot(Complex value) noexcept
{
    const float64 magnitude = math::Sqrt(GetMagnitude(value));
    const float64 angle = math::Atan2(value.Imaginary, value.Real) / 2;
    return {magnitude * math::Cos(angle), magnitude * math::Sin(angle)};
}

/// |z| below which the Faddeeva function is summed as its Taylor series; the largest term then stays below
/// exp(|z|^2), about 6e8, which keeps nine significant digits.
inline constexpr float64 FADDEEVA_SERIES_RADIUS = 4.5;
inline constexpr usize FADDEEVA_SERIES_TERMS = 512;
/// Relative size of the last Taylor terms summed.
inline constexpr float64 FADDEEVA_SERIES_FLOOR = 1e-18;
/// Depth of Laplace's continued fraction beyond FADDEEVA_SERIES_RADIUS.
inline constexpr usize FADDEEVA_FRACTION_DEPTH = 256;
/// w(z) = exp(-z^2) erfc(-i z) for Im z >= 0.
inline Complex ComputeUpperFaddeeva(Complex z) noexcept
{
    const float64 rootPi = math::Sqrt(math::kPi);
    if (GetMagnitude(z) < FADDEEVA_SERIES_RADIUS)
    {
        // w(z) = sum_n (i z)^n / Gamma(n / 2 + 1), the even and odd terms by their own recurrences.
        const Complex iz{-z.Imaginary, z.Real};
        const Complex izSquared = Multiply(iz, iz);
        Complex even{1, 0};
        Complex odd = Scale(iz, 2 / rootPi);
        Complex sum = Add(even, odd);
        for (usize k = 1; k < FADDEEVA_SERIES_TERMS; ++k)
        {
            const float64 order = static_cast<float64>(k);
            even = Scale(Multiply(even, izSquared), 1 / order);
            odd = Scale(Multiply(odd, izSquared), 1 / (order + 0.5));
            sum = Add(sum, Add(even, odd));
            if (GetMagnitude(even) + GetMagnitude(odd) < FADDEEVA_SERIES_FLOOR * GetMagnitude(sum))
            {
                break;
            }
        }
        return sum;
    }
    // w(z) = (i / sqrt(pi)) / (z - (1/2) / (z - 1 / (z - (3/2) / (z - ...)))).
    Complex fraction = z;
    for (usize k = FADDEEVA_FRACTION_DEPTH; k > 0; --k)
    {
        fraction = Subtract(z, Divide({static_cast<float64>(k) / 2, 0}, fraction));
    }
    return Divide({0, 1 / rootPi}, fraction);
}
/// The Faddeeva function w(z) = exp(-z^2) erfc(-i z); the lower half plane by w(z) = 2 exp(-z^2) - w(-z).
inline Complex ComputeFaddeeva(Complex z) noexcept
{
    if (z.Imaginary >= 0)
    {
        return ComputeUpperFaddeeva(z);
    }
    const Complex negativeSquare = Scale(Multiply(z, z), -1);
    return Subtract(Scale(Exponentiate(negativeSquare), 2), ComputeUpperFaddeeva({-z.Real, -z.Imaginary}));
}

/// Half-line Gaussian moments the analytic integral uses: t^0 to t^6.
inline constexpr usize MOMENT_COUNT = 7;
inline constexpr usize CUBIC_MOMENT = 3;
inline constexpr usize QUARTIC_MOMENT = 4;
inline constexpr usize SEXTIC_MOMENT = 6;
/// I_n = integral over t >= 0 of t^n exp(-a t^2 + i b t), Re a > 0. I_0 = (1/2) sqrt(pi / a) w(b / (2 sqrt a)); the
/// rest follow from integrating d/dt exp(-a t^2 + i b t) = (-2 a t + i b) exp(...) by parts:
/// I_1 = (1 + i b I_0) / (2 a) and I_(n+1) = (n I_(n-1) + i b I_n) / (2 a).
inline StaticArray<Complex, MOMENT_COUNT> ComputeHalfLineMoments(Complex a, float64 b) noexcept
{
    StaticArray<Complex, MOMENT_COUNT> moments{};
    const Complex root = ComputeSquareRoot(a);
    const Complex z = Divide({b, 0}, Scale(root, 2));
    moments[0] = Multiply(Divide({math::Sqrt(math::kPi) / 2, 0}, root), ComputeFaddeeva(z));
    const Complex twiceA = Scale(a, 2);
    const Complex ib{0, b};
    moments[1] = Divide(Add({1, 0}, Multiply(ib, moments[0])), twiceA);
    for (usize n = 1; n + 1 < MOMENT_COUNT; ++n)
    {
        moments[n + 1] = Divide(Add(Scale(moments[n - 1], static_cast<float64>(n)), Multiply(ib, moments[n])), twiceA);
    }
    return moments;
}

/// One piecewise Gaussian lobe of a detector function, in nanometres.
struct SpectralLobe final
{
    float64 Weight = 0;
    float64 MeanNanometers = 0;
    float64 LowerDeviationNanometers = 1;
    float64 UpperDeviationNanometers = 1;
};
inline constexpr usize MAXIMUM_LOBES = 3;
/// A detector function: a sum of piecewise Gaussian lobes.
struct SpectralBand final
{
    const char* Name = "";
    StaticArray<SpectralLobe, MAXIMUM_LOBES> Lobes{};
    usize LobeCount = 0;
};
inline SpectralBand MakeGaussianBand(const char* name, float64 meanNanometers, float64 deviationNanometers) noexcept
{
    SpectralBand band;
    band.Name = name;
    band.Lobes[0] = {1, meanNanometers, deviationNanometers, deviationNanometers};
    band.LobeCount = 1;
    return band;
}
/// The CIE 1931 2-degree colour-matching functions as spectral_sensor_layout.h declares them.
inline StaticArray<SpectralBand, 3> MakeCieBands() noexcept
{
    StaticArray<SpectralBand, 3> bands{};
    bands[0].Name = "CIE x";
    bands[0].Lobes[0] = {LUDUS_CIE_X_LOBE0_WEIGHT,
                         LUDUS_CIE_X_LOBE0_MEAN,
                         LUDUS_CIE_X_LOBE0_LOWER,
                         LUDUS_CIE_X_LOBE0_UPPER};
    bands[0].Lobes[1] = {LUDUS_CIE_X_LOBE1_WEIGHT,
                         LUDUS_CIE_X_LOBE1_MEAN,
                         LUDUS_CIE_X_LOBE1_LOWER,
                         LUDUS_CIE_X_LOBE1_UPPER};
    bands[0].Lobes[2] = {LUDUS_CIE_X_LOBE2_WEIGHT,
                         LUDUS_CIE_X_LOBE2_MEAN,
                         LUDUS_CIE_X_LOBE2_LOWER,
                         LUDUS_CIE_X_LOBE2_UPPER};
    bands[0].LobeCount = 3;
    bands[1].Name = "CIE y";
    bands[1].Lobes[0] = {LUDUS_CIE_Y_LOBE0_WEIGHT,
                         LUDUS_CIE_Y_LOBE0_MEAN,
                         LUDUS_CIE_Y_LOBE0_LOWER,
                         LUDUS_CIE_Y_LOBE0_UPPER};
    bands[1].Lobes[1] = {LUDUS_CIE_Y_LOBE1_WEIGHT,
                         LUDUS_CIE_Y_LOBE1_MEAN,
                         LUDUS_CIE_Y_LOBE1_LOWER,
                         LUDUS_CIE_Y_LOBE1_UPPER};
    bands[1].LobeCount = 2;
    bands[2].Name = "CIE z";
    bands[2].Lobes[0] = {LUDUS_CIE_Z_LOBE0_WEIGHT,
                         LUDUS_CIE_Z_LOBE0_MEAN,
                         LUDUS_CIE_Z_LOBE0_LOWER,
                         LUDUS_CIE_Z_LOBE0_UPPER};
    bands[2].Lobes[1] = {LUDUS_CIE_Z_LOBE1_WEIGHT,
                         LUDUS_CIE_Z_LOBE1_MEAN,
                         LUDUS_CIE_Z_LOBE1_LOWER,
                         LUDUS_CIE_Z_LOBE1_UPPER};
    bands[2].LobeCount = 2;
    return bands;
}
inline float64 EvaluateReferenceBand(const SpectralBand& band, float64 wavelengthNanometers) noexcept
{
    float64 sum = 0;
    for (usize index = 0; index < band.LobeCount; ++index)
    {
        const SpectralLobe& lobe = band.Lobes[index];
        const float64 deviation =
            wavelengthNanometers < lobe.MeanNanometers ? lobe.LowerDeviationNanometers : lobe.UpperDeviationNanometers;
        const float64 t = (wavelengthNanometers - lobe.MeanNanometers) / deviation;
        sum += lobe.Weight * math::Exp(-t * t / 2);
    }
    return sum;
}
/// The band's integral over every wavelength: each half lobe contributes w sigma sqrt(pi / 2).
inline float64 IntegrateReferenceBand(const SpectralBand& band) noexcept
{
    float64 sum = 0;
    for (usize index = 0; index < band.LobeCount; ++index)
    {
        const SpectralLobe& lobe = band.Lobes[index];
        sum +=
            lobe.Weight * (lobe.LowerDeviationNanometers + lobe.UpperDeviationNanometers) * math::Sqrt(math::kPi / 2);
    }
    return sum;
}
/// Phase derivatives of 2 pi Gamma / lambda about one lobe's mean: the phase at it and its first four Taylor
/// coefficients, d^n/dlambda^n / n! = 2 pi Gamma (-1)^n / mu^(n + 1).
inline constexpr usize PHASE_ORDERS = 5;
/// One half lobe's integral of exp(i phase) relative to the phase at the mean: the deviation is the half's, and
/// `sign` is +1 above the mean and -1 below it (t = sign (lambda - mu) >= 0).
inline Complex
IntegrateHalfLobePhase(float64 deviation, const StaticArray<float64, PHASE_ORDERS>& coefficients, float64 sign) noexcept
{
    const float64 linear = sign * coefficients[1];
    const float64 quadratic = coefficients[2];
    const float64 cubic = sign * coefficients[CUBIC_MOMENT];
    const float64 quartic = coefficients[QUARTIC_MOMENT];
    const StaticArray<Complex, MOMENT_COUNT> moments =
        ComputeHalfLineMoments({1 / (2 * deviation * deviation), -quadratic}, linear);
    // exp(i (c t^3 + q t^4)) ~ 1 + i (c t^3 + q t^4) - c^2 t^6 / 2.
    const Complex correction =
        Add(Multiply({0, cubic}, moments[CUBIC_MOMENT]), Multiply({0, quartic}, moments[QUARTIC_MOMENT]));
    return Add(Add(moments[0], correction), Scale(moments[SEXTIC_MOMENT], -cubic * cubic / 2));
}
/// The band's analytic integral of cos(2 pi Gamma / lambda) over every wavelength, Gamma in nanometres.
inline float64 IntegrateReferenceBandCosine(const SpectralBand& band, float64 opticalPathDifferenceNanometers) noexcept
{
    float64 sum = 0;
    for (usize index = 0; index < band.LobeCount; ++index)
    {
        const SpectralLobe& lobe = band.Lobes[index];
        StaticArray<float64, PHASE_ORDERS> coefficients{};
        float64 power = lobe.MeanNanometers;
        float64 sign = 1;
        for (usize order = 0; order < PHASE_ORDERS; ++order)
        {
            coefficients[order] = sign * math::kTau * opticalPathDifferenceNanometers / power;
            power *= lobe.MeanNanometers;
            sign = -sign;
        }
        const Complex halves = Add(IntegrateHalfLobePhase(lobe.UpperDeviationNanometers, coefficients, 1),
                                   IntegrateHalfLobePhase(lobe.LowerDeviationNanometers, coefficients, -1));
        sum += lobe.Weight * Multiply(Exponentiate({0, coefficients[0]}), halves).Real;
    }
    return sum;
}

/// The normal components of the ordinary and extraordinary wave vectors, in units of the vacuum wavenumber, of light
/// along `propagation` (unit) entering a plate of unit `normal` and unit optic `axis` from vacuum. The tangential
/// component t is conserved; q_o = sqrt(n_o^2 - |t|^2), and q_e is the positive root of the uniaxial dispersion
/// relation (n . A)^2 / n_o^2 + (|n|^2 - (n . A)^2) / n_e^2 = 1 for n = t + q N (N the normal facing along the
/// propagation), found by bisection.
struct NormalModes final
{
    float64 Ordinary = 0;
    float64 Extraordinary = 0;
};
inline constexpr usize BISECTION_STEPS = 200;
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the direction, normal and axis follow the plate model.
inline NormalModes ComputeReferenceNormalModes(math::Vector3d propagation,
                                               math::Vector3d normal,
                                               math::Vector3d axis,
                                               float64 ordinaryIndex,
                                               float64 extraordinaryIndex) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const math::Vector3d forward = math::Dot(propagation, normal) < 0 ? -normal : normal;
    const math::Vector3d tangential = propagation - forward * math::Dot(propagation, forward);
    const float64 tangentialSquared = math::Dot(tangential, tangential);
    NormalModes modes;
    modes.Ordinary = math::Sqrt(ordinaryIndex * ordinaryIndex - tangentialSquared);
    const auto residual = [&](float64 q) noexcept {
        const math::Vector3d waveVector = tangential + forward * q;
        const float64 along = math::Dot(waveVector, axis);
        const float64 across = math::Dot(waveVector, waveVector) - along * along;
        return along * along / (ordinaryIndex * ordinaryIndex) + across / (extraordinaryIndex * extraordinaryIndex) - 1;
    };
    float64 low = 0;
    float64 high = ordinaryIndex + extraordinaryIndex;
    for (usize step = 0; step < BISECTION_STEPS; ++step)
    {
        const float64 middle = (low + high) / 2;
        (residual(middle) < 0 ? low : high) = middle;
    }
    modes.Extraordinary = (low + high) / 2;
    return modes;
}

/// A unit vector across `propagation` (unit): `axis` projected across it.
inline math::Vector3d ProjectReferenceAxis(math::Vector3d propagation, math::Vector3d axis) noexcept
{
    const math::Vector3d projected = axis - propagation * math::Dot(axis, propagation);
    return projected * (1 / math::Length(projected));
}
/// The polariscope's intensity, as two coefficients of the plate's retardance delta: unit unpolarized light travelling
/// along `propagation` passes a linear polarizer along `polarizerAxis` (half its intensity, amplitude p), the plate
/// (the ordinary eigenpolarization o across the propagation and the optic axis, the extraordinary e = propagation x
/// o, whose component is delayed by delta) and a linear analyzer along `analyzerAxis` (unit a). The analyzer's
/// amplitude is (p . o)(o . a) + (p . e)(e . a) exp(i delta), so its intensity is Constant + Interference cos delta.
struct PolariscopeResponse final
{
    float64 Constant = 0;
    float64 Interference = 0;
};
// NOLINTBEGIN(bugprone-easily-swappable-parameters): light passes the polarizer, then the analyzer.
inline PolariscopeResponse MakeReferencePolariscope(math::Vector3d propagation,
                                                    math::Vector3d polarizerAxis,
                                                    math::Vector3d analyzerAxis,
                                                    math::Vector3d opticAxis) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const math::Vector3d polarizer = ProjectReferenceAxis(propagation, polarizerAxis);
    const math::Vector3d analyzer = ProjectReferenceAxis(propagation, analyzerAxis);
    const math::Vector3d ordinary = ProjectReferenceAxis(propagation, math::Cross(propagation, opticAxis));
    const math::Vector3d extraordinary = math::Cross(propagation, ordinary);
    const float64 ordinaryPath = math::Dot(polarizer, ordinary) * math::Dot(ordinary, analyzer);
    const float64 extraordinaryPath = math::Dot(polarizer, extraordinary) * math::Dot(extraordinary, analyzer);
    // Unpolarized light keeps half its intensity behind the polarizer.
    return {(ordinaryPath * ordinaryPath + extraordinaryPath * extraordinaryPath) / 2,
            ordinaryPath * extraordinaryPath};
}
/// The polariscope's Jones intensity at one retardance, from the amplitudes rather than the expanded response.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): light passes the polarizer, then the analyzer.
inline float64 MeasureReferencePolariscope(math::Vector3d propagation,
                                           math::Vector3d polarizerAxis,
                                           math::Vector3d analyzerAxis,
                                           math::Vector3d opticAxis,
                                           float64 retardance) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const math::Vector3d polarizer = ProjectReferenceAxis(propagation, polarizerAxis);
    const math::Vector3d analyzer = ProjectReferenceAxis(propagation, analyzerAxis);
    const math::Vector3d ordinary = ProjectReferenceAxis(propagation, math::Cross(propagation, opticAxis));
    const math::Vector3d extraordinary = math::Cross(propagation, ordinary);
    const Complex amplitude = Add(
        {math::Dot(polarizer, ordinary) * math::Dot(ordinary, analyzer), 0},
        Scale(Exponentiate({0, retardance}), math::Dot(polarizer, extraordinary) * math::Dot(extraordinary, analyzer)));
    const float64 magnitude = GetMagnitude(amplitude);
    return magnitude * magnitude / 2;
}

/// Composite Simpson integral of integrand over [first, last] with an even number of intervals.
template <typename Integrand>
float64 IntegrateSimpson(const Integrand& integrand, float64 first, float64 last, usize intervals) noexcept
{
    const float64 step = (last - first) / static_cast<float64>(intervals);
    float64 sum = integrand(first) + integrand(last);
    for (usize index = 1; index < intervals; ++index)
    {
        const float64 weight = index % 2 == 1 ? 4 : 2;
        sum += weight * integrand(first + step * static_cast<float64>(index));
    }
    return sum * step / 3;
}
} // namespace birefringent_plate_test
