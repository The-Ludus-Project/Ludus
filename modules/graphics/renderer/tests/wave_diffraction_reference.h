#pragma once
#include <ludus/foundation/base/core.h>

#include "wave_fresnel_reference.h"
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/wave_tracing.hpp>

// Analytic diffraction references for the UTD edge operator (issue #1612). They share no code with the production
// operator: Fresnel integrals come from the Simpson quadrature of wave_fresnel_reference.h, and Bessel functions from
// Schlafli's integral by Simpson quadrature. Every field is relative to the incident field at the receiver (the unit
// plane wave, or the unobstructed spherical wave of a point source), with the exp(+i omega t) convention of the
// operator: a path delay d multiplies the field by exp(-i k d).
//
// Thanks to Arnold Sommerfeld, "Mathematische Theorie der Diffraction", Mathematische Annalen 47, 317-374 (1896),
// https://doi.org/10.1007/BF01447273 , for the exact half-plane solution; the form used here follows Klaus D. Mielenz,
// "Optical Diffraction in Close Proximity to Plane Apertures. II. Comparison of Half-Plane Diffraction Theories",
// Journal of Research of NIST 108(1), 57-68 (2003), Appendix A, https://doi.org/10.6028/jres.108.006 .
// Thanks to Robert G. Kouyoumjian and Prabhakar H. Pathak, "A Uniform Geometrical Theory of Diffraction for an Edge in
// a Perfectly Conducting Surface", Proceedings of the IEEE 62(11), 1448-1461 (1974),
// https://doi.org/10.1109/PROC.1974.9651 , for the conducting-wedge coefficient (their Eq. 25, written here in its
// textbook four-cotangent form with the integers N+ and N- of their Eq. 27) and its transition function (Eq. 26).
// The wedge eigenfunction series is the classical separable solution of the perfectly conducting wedge under
// plane-wave incidence, due to H. M. Macdonald (1902) and collected in J. J. Bowman, T. B. A. Senior and
// P. L. E. Uslenghi, "Electromagnetic and Acoustic Scattering by Simple Shapes", North-Holland (1969), Chapter 6
// ("The wedge"). Schlafli's integral for J_nu is from G. N. Watson, "A Treatise on the Theory of Bessel Functions",
// 2nd ed., Cambridge (1944), Section 6.2.
namespace wave_test
{
using ludus::foundation::uint32;
namespace foundation = ludus::foundation;

/// Product of two fields.
inline WaveField MultiplyReferenceFields(WaveField first, WaveField second)
{
    return {first.Real * second.Real - first.Imaginary * second.Imaginary,
            first.Real * second.Imaginary + first.Imaginary * second.Real};
}
/// exp(i phase).
inline WaveField MakeReferencePhase(float64 phase)
{
    return {math::Cos(phase), math::Sin(phase)};
}
/// Field of a conducting edge or wedge under the two scalar boundary conditions.
struct ConductingFields final
{
    /// Dirichlet (soft) faces: the field vanishes on them.
    WaveField Soft{};
    /// Neumann (hard) faces: the field's normal derivative vanishes on them.
    WaveField Hard{};
};
/// The mean of the soft and hard fields. Their reflected geometric-optics fields and reflection-boundary diffraction
/// terms have opposite signs and cancel, leaving the incident field and its incident shadow-boundary terms.
inline WaveField AverageConductingFields(const ConductingFields& fields)
{
    return {0.5 * (fields.Soft.Real + fields.Hard.Real), 0.5 * (fields.Soft.Imaginary + fields.Hard.Imaginary)};
}

/// Sommerfeld's Fresnel function K(a) = exp(i pi/4) / sqrt(pi) times the integral of exp(-i t^2) from a to infinity:
/// one deep in the lit region, one half on the boundary and zero deep in the shadow. EvaluateFresnelEdge is the same
/// function of the Fresnel number v = a sqrt(2/pi).
inline WaveField EvaluateSommerfeldFunction(float64 argument)
{
    return EvaluateFresnelEdge(argument * math::Sqrt(2 / math::kPi));
}
/// Sommerfeld's exact solution for a unit plane wave on a perfectly conducting half-plane, relative to the plane wave
/// at the receiver. Angles are measured about the edge from the half-plane, across the exterior, to the source
/// direction (against the propagation) and to the receiver. distanceWavenumber is k rho sin(beta0): the wavenumber
/// times the receiver's distance from the edge line and the sine of the wave's angle to the edge.
inline ConductingFields
EvaluateSommerfeldHalfPlane(float64 sourceAngle, float64 receiverAngle, float64 distanceWavenumber)
{
    const float64 root = math::Sqrt(2 * distanceWavenumber);
    const WaveField incident = EvaluateSommerfeldFunction(-root * math::Cos(0.5 * (receiverAngle - sourceAngle)));
    const WaveField image = EvaluateSommerfeldFunction(-root * math::Cos(0.5 * (receiverAngle + sourceAngle)));
    // The image wave exp(i k rho cos(phi + phi')) relative to the incident wave exp(i k rho cos(phi - phi')).
    const WaveField reflected =
        MultiplyReferenceFields(image,
                                MakeReferencePhase(distanceWavenumber * (math::Cos(receiverAngle + sourceAngle) -
                                                                         math::Cos(receiverAngle - sourceAngle))));
    return
    {
        .Soft = {incident.Real - reflected.Real, incident.Imaginary - reflected.Imaginary},
        .Hard = {incident.Real + reflected.Real, incident.Imaginary + reflected.Imaginary},
    };
}

/// One observation of a perfectly conducting wedge for Kouyoumjian and Pathak's UTD.
struct ConductingWedgeObservation final
{
    /// n: the exterior wedge angle divided by pi.
    float64 WedgeIndex = 2;
    /// Angles about the edge from face 0, across the exterior, to the source and to the receiver.
    float64 SourceAngle = 0;
    float64 ReceiverAngle = 0;
    /// k L, with L = s s' sin^2(beta0) / (s + s') for a point source and s sin^2(beta0) for a plane wave.
    float64 DistanceWavenumber = 0;
    /// |R - S| / (s + s') for a point source, one for a plane wave: the diffracted field's spreading against the
    /// incident field's at the receiver.
    float64 Spreading = 1;
    /// k (s + s' - |R - S|) for a point source, k rho sin(beta0) (1 + cos(phi - phi')) for a plane wave.
    float64 DiffractedPhase = 0;
    /// The geometric-optics field reflected by face 0 and by face n relative to the incident field, used where that
    /// reflection exists (receiver angle below pi - phi' and above (2n - 1) pi - phi' respectively).
    WaveField FirstFaceReflection{};
    WaveField SecondFaceReflection{};
};
/// Kouyoumjian and Pathak's transition function F(X) = 2i sqrt(X) exp(iX) times the integral of exp(-i t^2) from
/// sqrt(X) to infinity, for X >= 0.
inline WaveField EvaluateKouyoumjianPathakTransition(float64 argument)
{
    const float64 root = math::Sqrt(argument);
    const WaveField rotated = MultiplyReferenceFields(MakeReferencePhase(argument), IntegrateFresnelTail(root));
    return {-2 * root * rotated.Imaginary, 2 * root * rotated.Real};
}
/// cot((pi + sign beta) / 2n) F(k L a_sign(beta)): one term of the wedge coefficient's bracket, with a_sign(beta) =
/// 2 cos^2((2 n pi N - beta) / 2) for the integer N that most nearly satisfies 2 pi n N - beta = sign pi.
inline WaveField
EvaluateKouyoumjianPathakTerm(float64 beta, float64 sign, const ConductingWedgeObservation& observation)
{
    const float64 wedgeIndex = observation.WedgeIndex;
    const float64 period = 2 * math::kPi * wedgeIndex;
    const float64 integer = math::Floor((beta + sign * math::kPi) / period + 0.5);
    const float64 half = 0.5 * (period * integer - beta);
    const float64 argument = observation.DistanceWavenumber * 2 * math::Cos(half) * math::Cos(half);
    const float64 cotangentAngle = (math::kPi + sign * beta) / (2 * wedgeIndex);
    const float64 cotangent = math::Cos(cotangentAngle) / math::Sin(cotangentAngle);
    const WaveField transition = EvaluateKouyoumjianPathakTransition(argument);
    return {cotangent * transition.Real, cotangent * transition.Imaginary};
}
/// Kouyoumjian and Pathak's UTD field of a perfectly conducting wedge, relative to the incident field at the receiver:
/// the incident and reflected geometric-optics fields plus the diffracted field of the soft and hard coefficients
/// -exp(-i pi/4) / (2 n sqrt(2 pi k)) [incident terms -/+ reflection terms]. Undefined exactly on a shadow boundary,
/// where a cotangent diverges against a vanishing transition function.
inline ConductingFields EvaluateKouyoumjianPathakWedge(const ConductingWedgeObservation& observation)
{
    const float64 difference = observation.ReceiverAngle - observation.SourceAngle;
    const float64 sum = observation.ReceiverAngle + observation.SourceAngle;
    WaveField incidentTerms = EvaluateKouyoumjianPathakTerm(difference, 1, observation);
    const WaveField incidentMinus = EvaluateKouyoumjianPathakTerm(difference, -1, observation);
    incidentTerms = {incidentTerms.Real + incidentMinus.Real, incidentTerms.Imaginary + incidentMinus.Imaginary};
    WaveField reflectionTerms = EvaluateKouyoumjianPathakTerm(sum, 1, observation);
    const WaveField reflectionMinus = EvaluateKouyoumjianPathakTerm(sum, -1, observation);
    reflectionTerms = {reflectionTerms.Real + reflectionMinus.Real,
                       reflectionTerms.Imaginary + reflectionMinus.Imaginary};
    // The coefficient times sqrt(k) and the spreading over sqrt(k L), delayed by the diffracted path difference.
    const float64 scale = -observation.Spreading / (2 * observation.WedgeIndex * math::Sqrt(2 * math::kPi) *
                                                    math::Sqrt(observation.DistanceWavenumber));
    const WaveField leading =
        MultiplyReferenceFields({scale * math::Cos(math::kPi / 4), -scale * math::Sin(math::kPi / 4)},
                                MakeReferencePhase(-observation.DiffractedPhase));
    const WaveField soft = MultiplyReferenceFields(
        leading,
        {incidentTerms.Real - reflectionTerms.Real, incidentTerms.Imaginary - reflectionTerms.Imaginary});
    const WaveField hard = MultiplyReferenceFields(
        leading,
        {incidentTerms.Real + reflectionTerms.Real, incidentTerms.Imaginary + reflectionTerms.Imaginary});
    ConductingFields fields{ .Soft = soft, .Hard = hard };
    if (math::Abs(difference) < math::kPi)
    {
        fields.Soft.Real += 1;
        fields.Hard.Real += 1;
    }
    const auto addReflection = [&fields](WaveField reflection) {
        fields.Soft = {fields.Soft.Real - reflection.Real, fields.Soft.Imaginary - reflection.Imaginary};
        fields.Hard = {fields.Hard.Real + reflection.Real, fields.Hard.Imaginary + reflection.Imaginary};
    };
    if (sum < math::kPi)
    {
        addReflection(observation.FirstFaceReflection);
    }
    if (sum > (2 * observation.WedgeIndex - 1) * math::kPi)
    {
        addReflection(observation.SecondFaceReflection);
    }
    return fields;
}
/// A plane-wave observation at distance parameter rho sin(beta0) (distanceWavenumber is k times it): the plane-wave
/// phases of the diffracted and reflected fields follow from the angles.
inline ConductingWedgeObservation MakePlaneWaveWedgeObservation(float64 wedgeIndex,
                                                                float64 sourceAngle,
                                                                float64 receiverAngle,
                                                                float64 distanceWavenumber)
{
    const float64 incidentPhase = distanceWavenumber * math::Cos(receiverAngle - sourceAngle);
    return
    {
        .WedgeIndex = wedgeIndex,
        .SourceAngle = sourceAngle,
        .ReceiverAngle = receiverAngle,
        .DistanceWavenumber = distanceWavenumber,
        .Spreading = 1,
        .DiffractedPhase = distanceWavenumber + incidentPhase,
        .FirstFaceReflection =
            MakeReferencePhase(distanceWavenumber * math::Cos(receiverAngle + sourceAngle) - incidentPhase),
        .SecondFaceReflection = MakeReferencePhase(
            distanceWavenumber * math::Cos(receiverAngle + sourceAngle - 2 * wedgeIndex * math::kPi) - incidentPhase),
    };
}

/// Unit direction at `angle` about the +y edge of the knife-edge and right-angle-wedge fixtures, measured from their
/// face 0 along -x (the half-plane, or the wedge's top face) towards +z: (-cos(angle), 0, sin(angle)). The wedge's
/// other face lies at three half turns. The scene guide's angles from +z towards +x are these minus a quarter turn.
inline math::Vector3d MakeEdgeArcDirection(float64 angle)
{
    return {-math::Cos(angle), 0, math::Sin(angle)};
}

/// Kouyoumjian and Pathak's observation of the right-angle-wedge fixture (wedge index 3/2, top face z = 0 over x <= 0
/// and side face x = 0 below it, edge along y through the origin) for a point source and a receiver in its normal plane
/// y = 0: the distance parameter, spreading and diffracted phase of the spherical wave, and the waves reflected from
/// the source's images in the two face planes, relative to the direct wave.
inline ConductingWedgeObservation
MakeRightAngleWedgePointObservation(math::Vector3d sourceWorld, math::Vector3d receiverWorld, float64 wavenumber)
{
    constexpr float64 RIGHT_ANGLE_WEDGE_INDEX = 1.5;
    const float64 sourceDistance = math::Sqrt(math::Dot(sourceWorld, sourceWorld));
    const float64 receiverDistance = math::Sqrt(math::Dot(receiverWorld, receiverWorld));
    const math::Vector3d directWorld = receiverWorld - sourceWorld;
    const float64 directDistance = math::Sqrt(math::Dot(directWorld, directWorld));
    const auto reflect = [&](math::Vector3d imageWorld) {
        const math::Vector3d imageDelta = receiverWorld - imageWorld;
        const float64 imageDistance = math::Sqrt(math::Dot(imageDelta, imageDelta));
        const WaveField phase = MakeReferencePhase(-wavenumber * (imageDistance - directDistance));
        const float64 amplitude = directDistance / imageDistance;
        return WaveField{amplitude * phase.Real, amplitude * phase.Imaginary};
    };
    const auto measureAngle = [](math::Vector3d pointWorld) {
        const float64 angle = math::Atan2(pointWorld.Z, -pointWorld.X);
        return angle < 0 ? angle + 2 * math::kPi : angle;
    };
    const float64 path = sourceDistance + receiverDistance;
    return
    {
        .WedgeIndex = RIGHT_ANGLE_WEDGE_INDEX,
        .SourceAngle = measureAngle(sourceWorld),
        .ReceiverAngle = measureAngle(receiverWorld),
        .DistanceWavenumber = wavenumber * sourceDistance * receiverDistance / path,
        .Spreading = directDistance / path,
        .DiffractedPhase = wavenumber * (path - directDistance),
        .FirstFaceReflection = reflect({sourceWorld.X, sourceWorld.Y, -sourceWorld.Z}),
        .SecondFaceReflection = reflect({-sourceWorld.X, sourceWorld.Y, sourceWorld.Z}),
    };
}

/// Simpson intervals of Schlafli's two Bessel integrals; both integrands are smooth, and the oscillatory one has at
/// most nu + x radians of phase over [0, pi].
inline constexpr usize BESSEL_OSCILLATORY_INTERVALS = 20000;
inline constexpr usize BESSEL_DECAYING_INTERVALS = 4000;
/// The decaying integrand exp(-x sinh t - nu t) is below exp(-BESSEL_DECAY_EXPONENT) past the truncation.
inline constexpr float64 BESSEL_DECAY_EXPONENT = 60;
/// Bessel function J_nu(x) of real order nu >= 0 and argument x > 0, from Schlafli's integral:
/// (1/pi) integral over [0, pi] of cos(nu t - x sin t) minus sin(nu pi)/pi times the integral over [0, infinity) of
/// exp(-x sinh t - nu t).
inline float64 EvaluateBesselFunction(float64 order, float64 argument)
{
    const float64 step = math::kPi / static_cast<float64>(BESSEL_OSCILLATORY_INTERVALS);
    float64 oscillatory = 1 + math::Cos(order * math::kPi);
    for (usize index = 1; index < BESSEL_OSCILLATORY_INTERVALS; ++index)
    {
        const float64 t = static_cast<float64>(index) * step;
        oscillatory += (index % 2 == 1 ? 4.0 : 2.0) * math::Cos(order * t - argument * math::Sin(t));
    }
    const float64 first = oscillatory * step / (3 * math::kPi);
    const float64 sine = math::Sin(order * math::kPi);
    if (sine == 0)
    {
        return first;
    }
    // x sinh(t) reaches the decay exponent at t = asinh(exponent / x); one more unit covers the order's own decay.
    const float64 ratio = BESSEL_DECAY_EXPONENT / argument;
    const float64 end = math::Log(ratio + math::Sqrt(ratio * ratio + 1)) + 1;
    const float64 decayStep = end / static_cast<float64>(BESSEL_DECAYING_INTERVALS);
    const auto integrand = [order, argument](float64 t) {
        const float64 growth = math::Exp(t);
        return math::Exp(-argument * 0.5 * (growth - 1 / growth) - order * t);
    };
    float64 decaying = integrand(0) + integrand(end);
    for (usize index = 1; index < BESSEL_DECAYING_INTERVALS; ++index)
    {
        decaying += (index % 2 == 1 ? 4.0 : 2.0) * integrand(static_cast<float64>(index) * decayStep);
    }
    return first - sine / math::kPi * decaying * decayStep / 3;
}
/// Most terms of a wedge eigenfunction series.
inline constexpr usize WEDGE_SERIES_MAX_TERMS = 384;
/// Orders beyond the argument by this margin contribute below binary64 resolution: J_nu(x) decays faster than
/// exponentially once nu exceeds x.
inline constexpr float64 WEDGE_SERIES_ORDER_MARGIN = 40;
/// The Bessel factors exp(i nu pi / 2) J_nu(k rho), nu = m / n, of the eigenfunction series of one wedge and radius.
struct ConductingWedgeSeries final
{
    float64 WedgeIndex = 2;
    float64 DistanceWavenumber = 0;
    foundation::StaticArray<WaveField, WEDGE_SERIES_MAX_TERMS> Factors{};
    usize TermCount = 0;
};
/// Tabulate the series of a wedge of index n at k rho; the number of terms covers orders up to k rho plus the margin.
inline ConductingWedgeSeries MakeConductingWedgeSeries(float64 wedgeIndex, float64 distanceWavenumber)
{
    ConductingWedgeSeries series;
    series.WedgeIndex = wedgeIndex;
    series.DistanceWavenumber = distanceWavenumber;
    const float64 terms = math::Floor(wedgeIndex * (distanceWavenumber + WEDGE_SERIES_ORDER_MARGIN)) + 1;
    series.TermCount = math::Min(static_cast<usize>(terms), WEDGE_SERIES_MAX_TERMS);
    for (usize term = 0; term < series.TermCount; ++term)
    {
        const float64 order = static_cast<float64>(term) / wedgeIndex;
        const float64 bessel = EvaluateBesselFunction(order, distanceWavenumber);
        const WaveField phase = MakeReferencePhase(order * math::kPi * 0.5);
        series.Factors[term] = {phase.Real * bessel, phase.Imaginary * bessel};
    }
    return series;
}
/// The exact fields of a unit plane wave on a perfectly conducting wedge at the series' radius, relative to the plane
/// wave at the receiver: soft = (4/n) sum over m >= 1, hard = (2/n) sum over m >= 0 with weight 2 beyond m = 0, of the
/// series factor times sin(nu phi') sin(nu phi) and cos(nu phi') cos(nu phi) respectively.
inline ConductingFields
EvaluateConductingWedgeSeries(const ConductingWedgeSeries& series, float64 sourceAngle, float64 receiverAngle)
{
    WaveField soft{};
    WaveField hard{};
    for (usize term = 0; term < series.TermCount; ++term)
    {
        const float64 order = static_cast<float64>(term) / series.WedgeIndex;
        const float64 sine = math::Sin(order * sourceAngle) * math::Sin(order * receiverAngle);
        const float64 cosine = math::Cos(order * sourceAngle) * math::Cos(order * receiverAngle);
        const float64 softWeight = 4 / series.WedgeIndex * sine;
        const float64 hardWeight = (term == 0 ? 2.0 : 4.0) / series.WedgeIndex * cosine;
        soft = {soft.Real + softWeight * series.Factors[term].Real,
                soft.Imaginary + softWeight * series.Factors[term].Imaginary};
        hard = {hard.Real + hardWeight * series.Factors[term].Real,
                hard.Imaginary + hardWeight * series.Factors[term].Imaginary};
    }
    // Divide by the incident plane wave exp(i k rho cos(phi - phi')) at the receiver.
    const WaveField inverse = MakeReferencePhase(-series.DistanceWavenumber * math::Cos(receiverAngle - sourceAngle));
    return { .Soft = MultiplyReferenceFields(soft, inverse), .Hard = MultiplyReferenceFields(hard, inverse) };
}
} // namespace wave_test
