#pragma once
// Issue #2954: the frame-singularity sweep of polarimetric wave tracing (render-graph-authoring.md, "Frame and grazing
// singularities"). Each case is one or two scattering events between a light, optionally behind an ideal linear
// polarizer, and a sensor, optionally behind an ideal linear analyzer, at incidence directions from normal to grazing
// incidence and with polarizer axes near the propagation. ComputeReferenceMeasurement transports the light's Stokes
// vector forward in binary64 with explicit s/p frames and atan2 frame angles, and takes the glass transmittances from
// the textbook amplitude transmission coefficients; the code under test carries the camera's adjoint covector backward
// in binary32 (wave_polarization.cpp, and its twin wave_polarization.slang on the GPU). The two share only the declared
// conventions: Stokes frames (x, y = P x x, P), x = p and the normalized (1, b, c, d) Mueller matrices.
#include "../src/internal/wave_polarization.h"
#include "wave_polarization_sweep_layout.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::renderer_tests::wave_polarization_sweep
{
using namespace foundation;
namespace internal = graphics::renderer::internal;

/// A binary64 complex number for the independent Fresnel references.
struct Complex64 final
{
    float64 Real = 0;
    float64 Imaginary = 0;
};
inline Complex64 Multiply(Complex64 first, Complex64 second) noexcept
{
    return {first.Real * second.Real - first.Imaginary * second.Imaginary,
            first.Real * second.Imaginary + first.Imaginary * second.Real};
}
inline Complex64 Divide(Complex64 numerator, Complex64 denominator) noexcept
{
    const float64 squared = denominator.Real * denominator.Real + denominator.Imaginary * denominator.Imaginary;
    const Complex64 product = Multiply(numerator, {denominator.Real, -denominator.Imaginary});
    return {product.Real / squared, product.Imaginary / squared};
}
inline float64 GetSquaredMagnitude(Complex64 value) noexcept
{
    return value.Real * value.Real + value.Imaginary * value.Imaginary;
}
/// The square root whose real part is nonnegative, from the polar form.
inline Complex64 ComputeSquareRoot(Complex64 value) noexcept
{
    const float64 magnitude = math::Sqrt(math::Sqrt(GetSquaredMagnitude(value)));
    const float64 angle = math::Atan2(value.Imaginary, value.Real) / 2;
    return {magnitude * math::Cos(angle), magnitude * math::Sin(angle)};
}
/// The textbook amplitude reflection coefficients r_s and r_p for light from vacuum onto index n + i kappa at the
/// incident cosine `cosine`.
inline void ComputeReferenceFresnelAtCosine(float64 cosine,
                                            Complex64 eta,
                                            // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): r_s then r_p.
                                            Complex64& outPerpendicular,
                                            Complex64& outParallel) noexcept
{
    const float64 sineSquared = 1 - cosine * cosine;
    const Complex64 etaSquared = Multiply(eta, eta);
    // eta cos_t = sqrt(eta^2 - sin^2).
    const Complex64 etaTransmittedCosine = ComputeSquareRoot({etaSquared.Real - sineSquared, etaSquared.Imaginary});
    outPerpendicular = Divide({cosine - etaTransmittedCosine.Real, -etaTransmittedCosine.Imaginary},
                              {cosine + etaTransmittedCosine.Real, etaTransmittedCosine.Imaginary});
    // r_p = (eta^2 cos_i - eta cos_t) / (eta^2 cos_i + eta cos_t).
    const Complex64 etaSquaredCosine{etaSquared.Real * cosine, etaSquared.Imaginary * cosine};
    outParallel = Divide({etaSquaredCosine.Real - etaTransmittedCosine.Real,
                          etaSquaredCosine.Imaginary - etaTransmittedCosine.Imaginary},
                         {etaSquaredCosine.Real + etaTransmittedCosine.Real,
                          etaSquaredCosine.Imaginary + etaTransmittedCosine.Imaginary});
}
/// ComputeReferenceFresnelAtCosine at the incidence angle incidentRadians.
inline void ComputeReferenceFresnel(float64 incidentRadians,
                                    Complex64 eta,
                                    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): r_s then r_p.
                                    Complex64& outPerpendicular,
                                    Complex64& outParallel) noexcept
{
    ComputeReferenceFresnelAtCosine(math::Cos(incidentRadians), eta, outPerpendicular, outParallel);
}

/// The events of the sweep, as the transport builds them.
enum class SweepEventKind : uint32
{
    /// MakeWaveConductorMueller of Eta at Cosine.
    Conductor = LUDUS_WAVE_POLARIZATION_SWEEP_CONDUCTOR_KIND,
    /// MakeWaveDielectricMueller of Eta.X at Cosine with IsThin, IsViewerInside and IsReflected.
    Dielectric = LUDUS_WAVE_POLARIZATION_SWEEP_DIELECTRIC_KIND,
};
/// One scattering event: light travelling along IncidentWorld leaves along OutgoingWorld, in the plane of incidence of
/// NormalWorld; its normalized Mueller matrix applies to Weight of its value and the rest depolarizes.
struct SweepEvent final
{
    math::Vector3 IncidentWorld{0, 0, 1};
    math::Vector3 NormalWorld{0, 0, 1};
    math::Vector3 OutgoingWorld{0, 0, 1};
    float32 Cosine = 1;
    math::Vector2 Eta{1, 0};
    SweepEventKind Kind = SweepEventKind::Conductor;
    bool IsThin = false;
    bool IsViewerInside = false;
    bool IsReflected = true;
    float32 Weight = 1;
};
constexpr usize MAX_SWEEP_EVENTS = LUDUS_WAVE_POLARIZATION_SWEEP_MAX_EVENTS;
/// The geometries of the sweep: SweepAngleRadians is the incidence angle at the (first) event, or the angle between
/// the light and the view of a rough event.
enum class SweepGeometry : uint32
{
    ConductorMirror,
    RoughBackscatter,
    SolidReflection,
    SolidRefraction,
    InsideReflection,
    InsideRefraction,
    ThinReflection,
    ThinTransmission,
    SlabRelay,
    TotalReflectionThenConductor,
};
constexpr uint32 SWEEP_GEOMETRY_COUNT = 10;
/// The polarizers in front of the light and the sensor.
enum class SweepPolarizers : uint32
{
    /// A light polarizer and an analyzer, both across their propagations, at one of three analyzer angles.
    Crossed,
    /// An analyzer whose axis lies along the sensor's propagation.
    AnalyzerAlongPropagation,
    /// A light polarizer whose axis lies along the light's propagation.
    PolarizerAlongPropagation,
    /// A light polarizer and an unpolarized sensor.
    PolarizerOnly,
    /// An analyzer and an unpolarized light.
    AnalyzerOnly,
};
struct SweepCase final
{
    StaticArray<SweepEvent, MAX_SWEEP_EVENTS> Events{};
    usize EventCount = 0;
    math::Vector3 AnalyzerAxisWorld{1, 0, 0};
    bool HasAnalyzer = false;
    math::Vector3 LightAxisWorld{1, 0, 0};
    bool HasLightPolarizer = false;
    /// Cases of one group differ only in SweepAngleRadians, which increases with the index.
    uint32 Group = 0;
    SweepGeometry Geometry = SweepGeometry::ConductorMirror;
    SweepPolarizers Polarizers = SweepPolarizers::Crossed;
    float64 SweepAngleRadians = 0;
};

/// Incidence angles from normal to grazing incidence, with pairs around the frame switches of
/// ScatterWavePolarization: |i x n|^2 = 1e-10 (sine 1e-5), and |i x P|^2 = 1e-10 for a mirror (sine 5e-6) or a rough
/// event (light-to-view angle 1e-5, while |i x h|^2 switches at 2e-5).
constexpr StaticArray<float64, 23> SWEEP_ANGLES_RADIANS{{0,
                                                         1e-9,
                                                         1e-7,
                                                         1e-6,
                                                         4.9e-6,
                                                         5.1e-6,
                                                         9.9e-6,
                                                         1.01e-5,
                                                         1.99e-5,
                                                         2.01e-5,
                                                         1e-4,
                                                         1e-3,
                                                         1e-2,
                                                         0.1,
                                                         0.5,
                                                         0.8,
                                                         1.0,
                                                         1.3,
                                                         1.5,
                                                         math::kHalfPi - 1e-2,
                                                         math::kHalfPi - 1e-4,
                                                         math::kHalfPi - 1e-6,
                                                         math::kHalfPi}};
/// Azimuths of the plane of incidence about the normal.
constexpr StaticArray<float64, 3> SWEEP_AZIMUTHS_RADIANS{{0.3, 2.4, 4.4}};
/// Analyzer angles of SweepPolarizers::Crossed.
constexpr StaticArray<float64, 3> SWEEP_ANALYZER_RADIANS{{0, 1, 2}};
/// The analyzer's tilt out of the world xy plane.
constexpr float64 SWEEP_ANALYZER_TILT = 0.1;
/// A copper-like conductor at 633 nm.
constexpr math::Vector2 SWEEP_COPPER{0.27F, 3.41F};
constexpr float32 SWEEP_GLASS_ETA = 1.5F;
/// The depolarizing rough event's polarizing share.
constexpr float32 SWEEP_ROUGH_WEIGHT = 0.6F;
/// The rough event's view angle from its normal.
constexpr float64 SWEEP_ROUGH_VIEW_RADIANS = 0.4;
/// The reference's directions are unit binary64 vectors; below this squared sine two of them are parallel.
constexpr float64 REFERENCE_PARALLEL_SINE_SQUARED = 1e-24;
/// The reference evaluates transmission at grazing incidence as the limit at this cosine, where the binary64
/// transmittances are still exact to rounding.
constexpr float64 REFERENCE_GRAZING_COSINE = 1e-30;

inline math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
inline math::Vector3 Narrow(math::Vector3d value) noexcept
{
    return {static_cast<float32>(value.X), static_cast<float32>(value.Y), static_cast<float32>(value.Z)};
}
inline math::Vector3d MakeUnit(math::Vector3d value) noexcept
{
    return value * (1 / math::Sqrt(math::Dot(value, value)));
}
/// Any unit vector across the unit direction.
inline math::Vector3d MakeAnyAcross(math::Vector3d directionWorld) noexcept
{
    const math::Vector3d helperWorld =
        math::Abs(directionWorld.X) < math::Abs(directionWorld.Y) ? math::Vector3d{1, 0, 0} : math::Vector3d{0, 1, 0};
    return MakeUnit(math::Cross(directionWorld, helperWorld));
}
/// The unit binary64 direction of the binary32 input.
inline math::Vector3d WidenUnit(math::Vector3 value) noexcept
{
    return MakeUnit(Widen(value));
}

/// The binary64 normalized Mueller matrix (1, B, C, D) of an event, from the textbook Fresnel coefficients and the
/// amplitude transmission coefficients t_s = 2 cos_i / (cos_i + eta cos_t), t_p = 2 cos_i / (eta cos_i + cos_t),
/// T = (eta cos_t / cos_i) |t|^2. HasTransmittedWave is false for a transmission beyond the critical angle.
struct ReferenceMueller final
{
    float64 B = 0;
    float64 C = 1;
    float64 D = 0;
    bool HasTransmittedWave = true;
};
inline ReferenceMueller ComputeReferenceMueller(const SweepEvent& event) noexcept
{
    ReferenceMueller result;
    const float64 cosine = math::Clamp(static_cast<float64>(event.Cosine), 0.0, 1.0);
    if (event.Kind == SweepEventKind::Conductor)
    {
        Complex64 perpendicular;
        Complex64 parallel;
        ComputeReferenceFresnelAtCosine(cosine,
                                        {static_cast<float64>(event.Eta.X), static_cast<float64>(event.Eta.Y)},
                                        perpendicular,
                                        parallel);
        const float64 a = (GetSquaredMagnitude(parallel) + GetSquaredMagnitude(perpendicular)) / 2;
        const Complex64 cross = Multiply(perpendicular, {parallel.Real, -parallel.Imaginary});
        result.B = (GetSquaredMagnitude(parallel) - GetSquaredMagnitude(perpendicular)) / 2 / a;
        result.C = cross.Real / a;
        result.D = cross.Imaginary / a;
        return result;
    }
    const float64 eta = event.IsThin == false && event.IsViewerInside == true ? 1 / static_cast<float64>(event.Eta.X)
                                                                              : static_cast<float64>(event.Eta.X);
    Complex64 perpendicular;
    Complex64 parallel;
    ComputeReferenceFresnelAtCosine(cosine, {eta, 0}, perpendicular, parallel);
    const float64 reflectanceS = GetSquaredMagnitude(perpendicular);
    const float64 reflectanceP = GetSquaredMagnitude(parallel);
    const Complex64 cross = Multiply(perpendicular, {parallel.Real, -parallel.Imaginary});
    if (event.IsThin == false && event.IsReflected == true)
    {
        const float64 a = (reflectanceP + reflectanceS) / 2;
        result.B = (reflectanceP - reflectanceS) / 2 / a;
        result.C = cross.Real / a;
        result.D = cross.Imaginary / a;
        return result;
    }
    // Transmission through the interface, at the grazing limit's cosine for a grazing event.
    const float64 transmissionCosine = math::Max(cosine, REFERENCE_GRAZING_COSINE);
    const float64 transmittedCosineSquared = 1 - (1 - transmissionCosine * transmissionCosine) / (eta * eta);
    if (transmittedCosineSquared <= 0)
    {
        result.HasTransmittedWave = false;
        return result;
    }
    const float64 transmittedCosine = math::Sqrt(transmittedCosineSquared);
    const float64 amplitudeS = 2 * transmissionCosine / (transmissionCosine + eta * transmittedCosine);
    const float64 amplitudeP = 2 * transmissionCosine / (eta * transmissionCosine + transmittedCosine);
    const float64 power = eta * transmittedCosine / transmissionCosine;
    const float64 transmittanceS = power * amplitudeS * amplitudeS;
    const float64 transmittanceP = power * amplitudeP * amplitudeP;
    if (event.IsThin == false)
    {
        const float64 a = (transmittanceP + transmittanceS) / 2;
        result.B = (transmittanceP - transmittanceS) / 2 / a;
        result.C = math::Sqrt(transmittanceS * transmittanceP) / a;
        return result;
    }
    // The declared thin-glass model: incoherent internal reflections per polarization, R_thin = 2R / (1 + R) and
    // T_thin = T / (1 + R), and the coherent cross term of every order, 1 - R_s R_p = T_s + T_p - T_s T_p.
    const float64 crossTransmittance =
        transmittanceS * transmittanceP / (transmittanceS + transmittanceP - transmittanceS * transmittanceP);
    if (event.IsReflected == true)
    {
        const float64 thinS = 2 * reflectanceS / (1 + reflectanceS);
        const float64 thinP = 2 * reflectanceP / (1 + reflectanceP);
        const float64 a = (thinP + thinS) / 2;
        result.B = (thinP - thinS) / 2 / a;
        result.C = cross.Real * (1 + crossTransmittance) / a;
        result.D = cross.Imaginary * (1 + crossTransmittance) / a;
        return result;
    }
    const float64 thinS = transmittanceS / (1 + reflectanceS);
    const float64 thinP = transmittanceP / (1 + reflectanceP);
    const float64 a = (thinP + thinS) / 2;
    result.B = (thinP - thinS) / 2 / a;
    result.C = crossTransmittance / a;
    return result;
}

/// A binary64 Stokes vector in the frame (AxisWorld, Cross(PropagationWorld, AxisWorld), PropagationWorld).
struct ReferenceStokes final
{
    StaticArray<float64, 4> Parameters{};
    math::Vector3d AxisWorld{1, 0, 0};
    math::Vector3d PropagationWorld{0, 0, 1};
};
/// Express the Stokes vector in the frame whose x axis is axisWorld, across the same propagation.
inline void RotateReferenceStokes(ReferenceStokes& inoutStokes, math::Vector3d axisWorld) noexcept
{
    const math::Vector3d axisYWorld = math::Cross(inoutStokes.PropagationWorld, inoutStokes.AxisWorld);
    const float64 angle = math::Atan2(math::Dot(axisWorld, axisYWorld), math::Dot(axisWorld, inoutStokes.AxisWorld));
    const float64 cosine = math::Cos(2 * angle);
    const float64 sine = math::Sin(2 * angle);
    const float64 first = inoutStokes.Parameters[1];
    const float64 second = inoutStokes.Parameters[2];
    inoutStokes.Parameters[1] = cosine * first + sine * second;
    inoutStokes.Parameters[2] = -sine * first + cosine * second;
    inoutStokes.AxisWorld = axisWorld;
}
/// The binary64 measurement of the case: the light's Stokes vector transported forward through its events.
inline float64 ComputeReferenceMeasurement(const SweepCase& sweepCase) noexcept
{
    ReferenceStokes stokes;
    stokes.PropagationWorld = WidenUnit(sweepCase.Events[0].IncidentWorld);
    stokes.AxisWorld = MakeAnyAcross(stokes.PropagationWorld);
    stokes.Parameters = {{1, 0, 0, 0}};
    if (sweepCase.HasLightPolarizer == true)
    {
        const math::Vector3d axisWorld = WidenUnit(sweepCase.LightAxisWorld);
        const math::Vector3d projectedWorld =
            axisWorld - stokes.PropagationWorld * math::Dot(axisWorld, stokes.PropagationWorld);
        if (math::Dot(projectedWorld, projectedWorld) > REFERENCE_PARALLEL_SINE_SQUARED)
        {
            stokes.AxisWorld = MakeUnit(projectedWorld);
            stokes.Parameters = {{0.5, 0.5, 0, 0}};
        }
        else
        {
            // A polarizer of no transverse orientation: the average over its orientations.
            stokes.Parameters = {{0.5, 0, 0, 0}};
        }
    }
    for (usize index = 0; index < sweepCase.EventCount; ++index)
    {
        const SweepEvent& event = sweepCase.Events[index];
        const math::Vector3d incidentWorld = WidenUnit(event.IncidentWorld);
        const math::Vector3d normalWorld = WidenUnit(event.NormalWorld);
        const math::Vector3d outgoingWorld = WidenUnit(event.OutgoingWorld);
        stokes.PropagationWorld = incidentWorld;
        // Near normal incidence any s across the normal gives the same result: the Mueller matrix is then that of an
        // isotropic mirror or window.
        math::Vector3d perpendicularWorld = math::Cross(incidentWorld, normalWorld);
        if (math::Dot(perpendicularWorld, perpendicularWorld) <= REFERENCE_PARALLEL_SINE_SQUARED)
        {
            perpendicularWorld = MakeAnyAcross(incidentWorld);
        }
        perpendicularWorld = MakeUnit(perpendicularWorld);
        RotateReferenceStokes(stokes, MakeUnit(math::Cross(perpendicularWorld, incidentWorld)));
        const ReferenceMueller mueller = ComputeReferenceMueller(event);
        const float64 weight = static_cast<float64>(event.Weight);
        const StaticArray<float64, 4> s = stokes.Parameters;
        stokes.Parameters = {{s[0] + weight * mueller.B * s[1],
                              weight * (mueller.B * s[0] + s[1]),
                              weight * (mueller.C * s[2] + mueller.D * s[3]),
                              weight * (-mueller.D * s[2] + mueller.C * s[3])}};
        // The outgoing frame: x = p = s x P, y = s.
        math::Vector3d outgoingAxisWorld = math::Cross(perpendicularWorld, outgoingWorld);
        outgoingAxisWorld = MakeUnit(outgoingAxisWorld - outgoingWorld * math::Dot(outgoingAxisWorld, outgoingWorld));
        stokes.AxisWorld = outgoingAxisWorld;
        stokes.PropagationWorld = outgoingWorld;
    }
    if (sweepCase.HasAnalyzer == false)
    {
        return stokes.Parameters[0];
    }
    const math::Vector3d axisWorld = WidenUnit(sweepCase.AnalyzerAxisWorld);
    const math::Vector3d projectedWorld =
        axisWorld - stokes.PropagationWorld * math::Dot(axisWorld, stokes.PropagationWorld);
    if (math::Dot(projectedWorld, projectedWorld) <= REFERENCE_PARALLEL_SINE_SQUARED)
    {
        return 0.5 * stokes.Parameters[0];
    }
    RotateReferenceStokes(stokes, MakeUnit(projectedWorld));
    return 0.5 * (stokes.Parameters[0] + stokes.Parameters[1]);
}

/// The binary32 unit roundoff, which bounds the rounding of an event's cosine.
constexpr float64 BINARY32_EPSILON = 1.1920928955078125e-7;
/// A tolerance for the case: `base`, plus BINARY32_EPSILON / |cos_t| for each glass event. Near the critical angle
/// cos_t = sqrt(1 - sin_i^2 / eta^2) is ill-conditioned: binary32 resolves cos_t^2 only to about BINARY32_EPSILON, so
/// cos_t, and the Mueller matrix through it, only to about BINARY32_EPSILON / cos_t on either implementation. A relay
/// entering at grazing incidence leaves at the critical angle.
inline float64 GetConditionedTolerance(const SweepCase& sweepCase, float64 base) noexcept
{
    float64 tolerance = base;
    for (usize index = 0; index < sweepCase.EventCount; ++index)
    {
        const SweepEvent& event = sweepCase.Events[index];
        if (event.Kind != SweepEventKind::Dielectric || event.IsThin == true)
        {
            continue;
        }
        const float64 eta =
            event.IsViewerInside == true ? 1 / static_cast<float64>(event.Eta.X) : static_cast<float64>(event.Eta.X);
        const float64 cosine = static_cast<float64>(event.Cosine);
        const float64 transmittedCosineSquared = math::Abs(1 - (1 - cosine * cosine) / (eta * eta));
        tolerance +=
            BINARY32_EPSILON / math::Sqrt(math::Max(transmittedCosineSquared, BINARY32_EPSILON * BINARY32_EPSILON));
    }
    return tolerance;
}
/// Whether the reference defines every event of the case: no transmission beyond the critical angle.
inline bool HasReference(const SweepCase& sweepCase) noexcept
{
    for (usize index = 0; index < sweepCase.EventCount; ++index)
    {
        if (ComputeReferenceMueller(sweepCase.Events[index]).HasTransmittedWave == false)
        {
            return false;
        }
    }
    return true;
}

/// The normalized Mueller matrix of the event from the code under test.
inline math::Vector4 MakeSweepMueller(const SweepEvent& event) noexcept
{
    if (event.Kind == SweepEventKind::Conductor)
    {
        return internal::MakeWaveConductorMueller(event.Cosine, event.Eta);
    }
    return internal::MakeWaveDielectricMueller(event.Cosine,
                                               event.Eta.X,
                                               event.IsThin,
                                               event.IsViewerInside,
                                               event.IsReflected);
}
/// The sensor's measurement state before any event, expressed in its frame turned by the angle of (turn.X, turn.Y),
/// a unit vector: the same physical sensor in another frame.
inline internal::WavePolarization MakeSweepSensor(const SweepCase& sweepCase, math::Vector2 turn) noexcept
{
    internal::WavePolarization state =
        internal::MakeWaveSensorPolarization(sweepCase.Events[sweepCase.EventCount - 1].OutgoingWorld,
                                             sweepCase.AnalyzerAxisWorld,
                                             sweepCase.HasAnalyzer);
    const math::Vector3 axisYWorld = math::Cross(state.PropagationWorld, state.AxisWorld);
    state.AxisWorld = state.AxisWorld * turn.X + axisYWorld * turn.Y;
    state.Covector = internal::RotateWaveStokesToAxis(state.Covector, turn);
    return state;
}
/// The CPU oracle's measurement of the case: the camera's covector scattered backward through every event, as the
/// transport does, with the sensor's frame turned by `turn` (MakeSweepSensor).
inline float32
MeasureSweepCase(const SweepCase& sweepCase, math::Vector2 turn, internal::WavePolarization& outState) noexcept
{
    outState = MakeSweepSensor(sweepCase, turn);
    for (usize index = sweepCase.EventCount; index > 0; --index)
    {
        const SweepEvent& event = sweepCase.Events[index - 1];
        internal::ScatterWavePolarization(outState,
                                          event.IncidentWorld,
                                          event.NormalWorld,
                                          MakeSweepMueller(event),
                                          event.Weight);
    }
    return sweepCase.HasLightPolarizer == true
               ? internal::MeasureWaveLinearPolarizer(outState, sweepCase.LightAxisWorld)
               : internal::MeasureWaveUnpolarized(outState);
}

/// Refraction of the unit direction across the unit normal (facing against it) into relative index eta; false beyond
/// the critical angle.
inline bool TryRefract(math::Vector3d incidentWorld,
                       math::Vector3d normalWorld,
                       float64 eta,
                       math::Vector3d& outRefractedWorld) noexcept
{
    const float64 cosine = -math::Dot(incidentWorld, normalWorld);
    const float64 transmittedCosineSquared = 1 - (1 - cosine * cosine) / (eta * eta);
    if (transmittedCosineSquared < 0)
    {
        return false;
    }
    outRefractedWorld =
        MakeUnit(incidentWorld * (1 / eta) + normalWorld * (cosine / eta - math::Sqrt(transmittedCosineSquared)));
    return true;
}
inline math::Vector3d Reflect(math::Vector3d incidentWorld, math::Vector3d normalWorld) noexcept
{
    return incidentWorld - normalWorld * (2 * math::Dot(incidentWorld, normalWorld));
}
/// A binary32 event between the binary32 roundings of the directions, at their binary32 cosine.
inline SweepEvent
MakeSweepEvent(math::Vector3d incidentWorld, math::Vector3d normalWorld, math::Vector3d outgoingWorld) noexcept
{
    SweepEvent event;
    event.IncidentWorld = Narrow(incidentWorld);
    event.NormalWorld = Narrow(normalWorld);
    event.OutgoingWorld = Narrow(outgoingWorld);
    event.Cosine = math::Abs(math::Dot(event.IncidentWorld, event.NormalWorld));
    return event;
}
inline SweepEvent MakeSweepDielectric(math::Vector3d incidentWorld,
                                      math::Vector3d normalWorld,
                                      math::Vector3d outgoingWorld,
                                      bool isThin,
                                      bool isViewerInside,
                                      bool isReflected) noexcept
{
    SweepEvent event = MakeSweepEvent(incidentWorld, normalWorld, outgoingWorld);
    event.Kind = SweepEventKind::Dielectric;
    event.Eta = {SWEEP_GLASS_ETA, 0};
    event.IsThin = isThin;
    event.IsViewerInside = isViewerInside;
    event.IsReflected = isReflected;
    return event;
}
/// The events of `geometry` at angle `angle` in the plane of incidence of tangentWorld about the unit normal; false
/// when the geometry has no such configuration (refraction beyond the critical angle, or a rough event past a right
/// angle between the light and the view).
inline bool TryMakeSweepEvents(SweepGeometry geometry,
                               math::Vector3d normalWorld,
                               math::Vector3d tangentWorld,
                               float64 angle,
                               SweepCase& inoutCase) noexcept
{
    // Light arriving against the normal at `angle` from it.
    const math::Vector3d incidentWorld = MakeUnit(normalWorld * -math::Cos(angle) + tangentWorld * math::Sin(angle));
    const math::Vector3d reflectedWorld = Reflect(incidentWorld, normalWorld);
    inoutCase.EventCount = 1;
    switch (geometry)
    {
        case SweepGeometry::ConductorMirror:
            inoutCase.Events[0] = MakeSweepEvent(incidentWorld, normalWorld, reflectedWorld);
            inoutCase.Events[0].Eta = SWEEP_COPPER;
            return true;
        case SweepGeometry::RoughBackscatter: {
            // A rough conductor lobe seen at SWEEP_ROUGH_VIEW_RADIANS, lit from `angle` beside the view: the half
            // vector approaches the view, as at a retroreflection.
            const math::Vector3d bitangentWorld = math::Cross(normalWorld, tangentWorld);
            const math::Vector3d viewWorld = MakeUnit(normalWorld * math::Cos(SWEEP_ROUGH_VIEW_RADIANS) +
                                                      bitangentWorld * math::Sin(SWEEP_ROUGH_VIEW_RADIANS));
            const math::Vector3d lightWorld = MakeUnit(
                viewWorld * math::Cos(angle) + MakeUnit(math::Cross(viewWorld, tangentWorld)) * math::Sin(angle));
            const math::Vector3 viewSingle = Narrow(viewWorld);
            const math::Vector3 lightSingle = Narrow(lightWorld);
            // The half vector as the transport computes it, in binary32.
            const math::Vector3 sum = viewSingle + lightSingle;
            const math::Vector3 halfSingle = sum / math::Sqrt(math::Dot(sum, sum));
            SweepEvent& event = inoutCase.Events[0];
            event.IncidentWorld = -lightSingle;
            event.NormalWorld = halfSingle;
            event.OutgoingWorld = viewSingle;
            event.Cosine = math::Dot(viewSingle, halfSingle);
            event.Eta = SWEEP_COPPER;
            event.Weight = SWEEP_ROUGH_WEIGHT;
            return true;
        }
        case SweepGeometry::SolidReflection:
            inoutCase.Events[0] = MakeSweepDielectric(incidentWorld, normalWorld, reflectedWorld, false, false, true);
            return true;
        case SweepGeometry::SolidRefraction: {
            math::Vector3d refractedWorld;
            if (TryRefract(incidentWorld, normalWorld, static_cast<float64>(SWEEP_GLASS_ETA), refractedWorld) == false)
            {
                return false;
            }
            inoutCase.Events[0] = MakeSweepDielectric(incidentWorld, normalWorld, refractedWorld, false, false, false);
            return true;
        }
        case SweepGeometry::InsideReflection:
            inoutCase.Events[0] = MakeSweepDielectric(incidentWorld, normalWorld, reflectedWorld, false, true, true);
            return true;
        case SweepGeometry::InsideRefraction: {
            math::Vector3d refractedWorld;
            if (TryRefract(incidentWorld, normalWorld, 1 / static_cast<float64>(SWEEP_GLASS_ETA), refractedWorld) ==
                false)
            {
                return false;
            }
            inoutCase.Events[0] = MakeSweepDielectric(incidentWorld, normalWorld, refractedWorld, false, true, false);
            return true;
        }
        case SweepGeometry::ThinReflection:
            inoutCase.Events[0] = MakeSweepDielectric(incidentWorld, normalWorld, reflectedWorld, true, false, true);
            return true;
        case SweepGeometry::ThinTransmission:
            inoutCase.Events[0] = MakeSweepDielectric(incidentWorld, normalWorld, incidentWorld, true, false, false);
            return true;
        case SweepGeometry::SlabRelay: {
            // A relay through a slab with parallel faces: in through the front face, out through the back face.
            math::Vector3d insideWorld;
            math::Vector3d leavingWorld;
            if (TryRefract(incidentWorld, normalWorld, static_cast<float64>(SWEEP_GLASS_ETA), insideWorld) == false ||
                TryRefract(insideWorld, normalWorld, 1 / static_cast<float64>(SWEEP_GLASS_ETA), leavingWorld) == false)
            {
                return false;
            }
            inoutCase.Events[0] = MakeSweepDielectric(incidentWorld, normalWorld, insideWorld, false, false, false);
            inoutCase.Events[1] = MakeSweepDielectric(insideWorld, normalWorld, leavingWorld, false, true, false);
            inoutCase.EventCount = 2;
            return true;
        }
        case SweepGeometry::TotalReflectionThenConductor: {
            // Reflection inside glass, totally beyond the critical angle, then by a conductor: both events retard, so
            // the result depends on S3's sign conventions.
            inoutCase.Events[0] = MakeSweepDielectric(incidentWorld, normalWorld, reflectedWorld, false, true, true);
            math::Vector3d mirrorWorld = MakeUnit({-0.5, 0.4, 0.2});
            if (math::Dot(reflectedWorld, mirrorWorld) > 0)
            {
                mirrorWorld = -mirrorWorld;
            }
            inoutCase.Events[1] = MakeSweepEvent(reflectedWorld, mirrorWorld, Reflect(reflectedWorld, mirrorWorld));
            inoutCase.Events[1].Eta = SWEEP_COPPER;
            inoutCase.EventCount = 2;
            return true;
        }
    }
    return false;
}
/// Every case of the sweep, grouped by geometry, normal, azimuth and polarizers, with increasing angles in a group.
inline Array<SweepCase> MakeSweepCases()
{
    // A generic normal and two axis-aligned ones: along z, binary32 directions near the normal are exact; along y,
    // MakeWavePolarizationAxis switches its helper axis.
    const StaticArray<math::Vector3d, 3> normals{{MakeUnit({0.3, -0.2, 0.93}), {0, 0, 1}, {0, 1, 0}}};
    const math::Vector3d lightAxisWorld = MakeUnit({1, 0.3, -0.2});
    Array<SweepCase> cases;
    uint32 group = 0;
    for (uint32 geometryIndex = 0; geometryIndex < SWEEP_GEOMETRY_COUNT; ++geometryIndex)
    {
        const SweepGeometry geometry = static_cast<SweepGeometry>(geometryIndex);
        for (const math::Vector3d& normalWorld : normals)
        {
            const math::Vector3d firstTangentWorld = MakeAnyAcross(normalWorld);
            const math::Vector3d secondTangentWorld = math::Cross(normalWorld, firstTangentWorld);
            for (const float64 azimuth : SWEEP_AZIMUTHS_RADIANS)
            {
                const math::Vector3d tangentWorld =
                    firstTangentWorld * math::Cos(azimuth) + secondTangentWorld * math::Sin(azimuth);
                // Crossed polarizers at three analyzer angles, then the four other arrangements.
                constexpr uint32 ARRANGEMENT_COUNT = 7;
                for (uint32 arrangement = 0; arrangement < ARRANGEMENT_COUNT; ++arrangement)
                {
                    for (const float64 angle : SWEEP_ANGLES_RADIANS)
                    {
                        SweepCase sweepCase;
                        if (TryMakeSweepEvents(geometry, normalWorld, tangentWorld, angle, sweepCase) == false)
                        {
                            continue;
                        }
                        sweepCase.Group = group;
                        sweepCase.Geometry = geometry;
                        sweepCase.SweepAngleRadians = angle;
                        const float64 analyzerAngle =
                            SWEEP_ANALYZER_RADIANS[math::Min(arrangement, static_cast<uint32>(2))];
                        sweepCase.AnalyzerAxisWorld =
                            Narrow(MakeUnit({math::Cos(analyzerAngle), math::Sin(analyzerAngle), SWEEP_ANALYZER_TILT}));
                        sweepCase.LightAxisWorld = Narrow(lightAxisWorld);
                        sweepCase.HasAnalyzer = true;
                        sweepCase.HasLightPolarizer = true;
                        sweepCase.Polarizers =
                            arrangement < 3 ? SweepPolarizers::Crossed : static_cast<SweepPolarizers>(arrangement - 2);
                        switch (sweepCase.Polarizers)
                        {
                            case SweepPolarizers::Crossed:
                                break;
                            case SweepPolarizers::AnalyzerAlongPropagation:
                                sweepCase.AnalyzerAxisWorld = sweepCase.Events[sweepCase.EventCount - 1].OutgoingWorld;
                                break;
                            case SweepPolarizers::PolarizerAlongPropagation:
                                sweepCase.LightAxisWorld = -sweepCase.Events[0].IncidentWorld;
                                break;
                            case SweepPolarizers::PolarizerOnly:
                                sweepCase.HasAnalyzer = false;
                                break;
                            case SweepPolarizers::AnalyzerOnly:
                                sweepCase.HasLightPolarizer = false;
                                break;
                        }
                        cases.Add(sweepCase);
                    }
                    ++group;
                }
            }
        }
    }
    return cases;
}
} // namespace ludus::renderer_tests::wave_polarization_sweep
