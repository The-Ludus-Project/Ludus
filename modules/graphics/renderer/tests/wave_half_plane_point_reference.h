#pragma once
#include <ludus/foundation/base/core.h>

#include "wave_fresnel_reference.h"
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/wave_tracing.hpp>

// The exact field of a point source behind an absorbing half-plane (issue 3689), for the virtual detector's tests. It
// shares no code with the UTD operator, whose point-source coefficient is asymptotic in kL, nor with its references.
//
// Thanks to H. M. Macdonald, "A Class of Diffraction Problems", Proceedings of the London Mathematical Society s2-14,
// 410-427 (1915), https://doi.org/10.1112/plms/s2_14.1.410 , for the solution, and to J. J. Bowman, T. B. A. Senior
// and P. L. E. Uslenghi, "Electromagnetic and Acoustic Scattering by Simple Shapes", North-Holland (1969), Chapter 8
// ("The half-plane"), for its collected form: with the soft or hard conductor's image term dropped, as their mean does,
// the field is proportional to the integral of H1^(2)(k R cosh t) from -m to infinity, where R is the source-receiver
// distance and sinh m = 2 sqrt(rho rho') cos((phi - phi') / 2) / R. The whole line's integral is the free-space field.
namespace wave_test
{
/// Source and receiver of a half-plane, about its edge line.
struct HalfPlanePointObservation final
{
    float64 SourceRadiusWorld = 0;   ///< Distance of the source from the edge line, in metres.
    float64 ReceiverRadiusWorld = 0; ///< Distance of the receiver from the edge line, in metres.
    float64 AlongWorld = 0;          ///< Offset from source to receiver along the edge, in metres.
    float64 AngleDifference = 0;     ///< Receiver's angle about the edge from the face, minus the source's.
    float64 Wavenumber = 0;          ///< Radians per metre.
};
namespace point_reference
{
/// Simpson intervals over the contour, which resolve the slowest oscillation of the tests' largest k R.
inline constexpr usize INTERVALS = 60000;
/// The contour t = begin + s (1 - i / 2): exp(-i z) decays along it, so a finite span holds the integral.
inline constexpr float64 SPAN = 2.5;
inline constexpr float64 DESCENT = -0.5;
/// Terms of Hankel's asymptotic series, exact to rounding for |z| above 15 or so.
inline constexpr usize HANKEL_TERMS = 24;
inline WaveField Multiply(WaveField first, WaveField second)
{
    return {first.Real * second.Real - first.Imaginary * second.Imaginary,
            first.Real * second.Imaginary + first.Imaginary * second.Real};
}
inline WaveField Divide(WaveField first, WaveField second)
{
    const float64 power = second.Real * second.Real + second.Imaginary * second.Imaginary;
    return Multiply(first, {second.Real / power, -second.Imaginary / power});
}
inline WaveField Exponentiate(WaveField exponent)
{
    const float64 scale = math::Exp(exponent.Real);
    return {scale * math::Cos(exponent.Imaginary), scale * math::Sin(exponent.Imaginary)};
}
/// Principal square root of a value with a positive real part.
inline WaveField TakeRoot(WaveField value)
{
    const float64 magnitude = math::Sqrt(value.Real * value.Real + value.Imaginary * value.Imaginary);
    const float64 real = math::Sqrt(0.5 * (magnitude + value.Real));
    return {real, value.Imaginary / (2 * real)};
}
/// H1^(2)(z) sqrt(pi / 2) exp(-3 i pi / 4) by Hankel's asymptotic series, for large |z| with a positive real part. The
/// constant factor cancels in the field's ratio.
inline WaveField EvaluateScaledHankel(WaveField argument)
{
    constexpr float64 ORDER_FACTOR = 4;
    constexpr float64 SERIES_DENOMINATOR = 8;
    constexpr float64 CONVERGED = 1e-17;
    WaveField term{1, 0};
    WaveField sum = term;
    float64 previous = 1;
    for (usize index = 1; index < HANKEL_TERMS; ++index)
    {
        const float64 odd = 2 * static_cast<float64>(index) - 1;
        const float64 factor = (ORDER_FACTOR - odd * odd) / (static_cast<float64>(index) * SERIES_DENOMINATOR);
        term = Divide(Multiply(term, {0, -factor}), argument);
        const float64 magnitude = math::Abs(term.Real) + math::Abs(term.Imaginary);
        if (magnitude > previous || magnitude < CONVERGED)
        {
            break;
        }
        previous = magnitude;
        sum = {sum.Real + term.Real, sum.Imaginary + term.Imaginary};
    }
    const WaveField phase = Exponentiate({argument.Imaginary, -argument.Real});
    return Multiply(Divide(phase, TakeRoot(argument)), sum);
}
/// Integral of the scaled Hankel function of distanceWavenumber cosh t from `begin` >= 0 to infinity.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the integral's start, then its argument's scale
inline WaveField IntegrateTail(float64 begin, float64 distanceWavenumber, usize intervals)
{
    const auto evaluate = [&](float64 s) {
        const float64 real = begin + s;
        const float64 imaginary = DESCENT * s;
        const float64 growing = math::Exp(real);
        const float64 cosine = 0.5 * (growing + 1 / growing) * math::Cos(imaginary);
        const float64 sine = 0.5 * (growing - 1 / growing) * math::Sin(imaginary);
        WaveField argument;
        argument.Real = distanceWavenumber * cosine;
        argument.Imaginary = distanceWavenumber * sine;
        return EvaluateScaledHankel(argument);
    };
    const float64 step = SPAN / static_cast<float64>(intervals);
    const WaveField first = evaluate(0);
    const WaveField last = evaluate(SPAN);
    WaveField sum{first.Real + last.Real, first.Imaginary + last.Imaginary};
    for (usize index = 1; index < intervals; ++index)
    {
        const WaveField value = evaluate(static_cast<float64>(index) * step);
        const float64 weight = index % 2 == 1 ? 4 : 2;
        sum = {sum.Real + weight * value.Real, sum.Imaginary + weight * value.Imaginary};
    }
    constexpr float64 SIMPSON_DENOMINATOR = 3;
    return Multiply({sum.Real * step / SIMPSON_DENOMINATOR, sum.Imaginary * step / SIMPSON_DENOMINATOR}, {1, DESCENT});
}
} // namespace point_reference
/// Field at the receiver relative to the unobstructed point source, with phases exp(-i k r).
/// @param intervals Even number of Simpson intervals. Fewer suffice when k R is small; check them against the default.
inline WaveField EvaluateHalfPlanePointField(const HalfPlanePointObservation& observation,
                                             usize intervals = point_reference::INTERVALS)
{
    const float64 source = observation.SourceRadiusWorld;
    const float64 receiver = observation.ReceiverRadiusWorld;
    const float64 distanceWorld = math::Sqrt(source * source + receiver * receiver -
                                             2 * source * receiver * math::Cos(observation.AngleDifference) +
                                             observation.AlongWorld * observation.AlongWorld);
    const float64 sine =
        2 * math::Sqrt(source * receiver) * math::Cos(0.5 * observation.AngleDifference) / distanceWorld;
    const float64 distanceWavenumber = observation.Wavenumber * distanceWorld;
    const float64 magnitude = math::Abs(sine);
    const float64 begin = math::Log(magnitude + math::Sqrt(magnitude * magnitude + 1));
    const WaveField half = point_reference::IntegrateTail(0, distanceWavenumber, intervals);
    const WaveField whole{2 * half.Real, 2 * half.Imaginary};
    WaveField lit = point_reference::IntegrateTail(begin, distanceWavenumber, intervals);
    if (sine >= 0)
    {
        lit = {whole.Real - lit.Real, whole.Imaginary - lit.Imaginary};
    }
    return point_reference::Divide(lit, whole);
}
} // namespace wave_test
