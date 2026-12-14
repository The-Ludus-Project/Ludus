#pragma once
#include "math.slang"
#include "wave_field.slang"
#include "wave_polarization_layout.h"
// Polarimetric wave tracing: the binary32 twin of wave_polarization.cpp, which owns the attribution (Steinberg and
// Pharr 2026, "Wave Tracing: Generalizing The Path Integral To Wave Optics", Section 3; Steinberg, Sen and Yan 2022,
// "Towards Practical Physical-Optics Rendering", for the s/p Stokes frames and Eq. (29)'s Fresnel Mueller matrix),
// the declared representation and its limits (render-graph-authoring.md, "Polarimetric wave tracing").
//
// Stokes vectors are expressed in a right-handed frame (x, y = cross(propagation, x), propagation) of the light's
// propagation direction, with S1 = I_x - I_y and S2 = I_+45 - I_-45 measured from x toward y: the conventions of the
// steinberg-physical-optics template. A path traced from the camera carries the adjoint of its measurement, a Stokes
// covector c with intensity c . S, and the frame in which it is expressed (WavePolarization). A scattering event with
// the Mueller matrix M maps the covector to M^T c; frame rotations act on covectors as on vectors. Volume (medium and
// subsurface) events scatter through the phase matrix of a declared WavePhaseModel in the frames of their scattering
// plane (ScatterWavePhasePolarization).
//
// Handedness: S3 = 2 Im(E_x conj(E_y)) for the field E e^{i(kz - wt)} of the Fresnel coefficients below, so S3 > 0 is
// right-handed light, (1, -i) / sqrt(2) for right-circular: its field turns clockwise as seen by an observer who looks
// toward the source (Born and Wolf; Chipman, Lam and Young, "Polarized Light and Optical Systems", 2018; opposite to
// the IEEE convention). A positive ellipticity angle chi in (1, cos 2chi cos 2psi, cos 2chi sin 2psi, sin 2chi) is
// right-handed, and chi = +-pi/4 is circular.
static const float WAVE_POLARIZATION_MAXIMUM_REFLECTANCE = 0.99;
/// Squared sine below which two directions are parallel for the plane of incidence, and below which an axis projected
/// across a propagation direction vanishes.
static const float WAVE_POLARIZATION_PARALLEL_SINE_SQUARED = 1e-10;
/// Absolute direction component below which MakeWavePolarizationAxis may use the y axis as its helper.
static const float WAVE_POLARIZATION_HELPER_COSINE = 0.9;
/// The power transmittance T = WAVE_POLARIZATION_TRANSMITTANCE_SCALE cos_i Re(...) / |...|^2 of a Fresnel interface;
/// see ComputeWaveReducedTransmittances.
static const float WAVE_POLARIZATION_TRANSMITTANCE_SCALE = 4;
/// The measurement of one camera path: the Stokes covector Covector in the frame (AxisWorld, cross(PropagationWorld,
/// AxisWorld), PropagationWorld), where PropagationWorld is the direction in which the measured light travels.
struct WavePolarization
{
    float4 Covector;
    float3 AxisWorld;
    float3 PropagationWorld;
};
/// axisWorld without its component along directionWorld.
float3 ProjectWavePolarizationAxis(float3 directionWorld, float3 axisWorld)
{
    return axisWorld - directionWorld * dot(axisWorld, directionWorld);
}
/// A unit axis across directionWorld: axisWorld projected across it, or a fixed helper's projection when axisWorld
/// is (anti)parallel to it.
float3 MakeWavePolarizationAxis(float3 directionWorld, float3 axisWorld)
{
    float3 projectedWorld = ProjectWavePolarizationAxis(directionWorld, axisWorld);
    float lengthSquared = dot(projectedWorld, projectedWorld);
    if (lengthSquared > WAVE_POLARIZATION_PARALLEL_SINE_SQUARED)
        return projectedWorld / sqrt(lengthSquared);
    float3 helperWorld = abs(directionWorld.y) < WAVE_POLARIZATION_HELPER_COSINE ? float3(0, 1, 0) : float3(1, 0, 0);
    return normalize(cross(helperWorld, directionWorld));
}
/// Express a Stokes vector (or covector) in a frame whose x axis is (axis.x, axis.y) in the current frame, a unit
/// vector: (cos phi, sin phi) of the angle phi from x toward y. Avoids the angle itself.
float4 RotateWaveStokesToAxis(float4 stokes, float2 axis)
{
    float cosine = axis.x * axis.x - axis.y * axis.y;
    float sine = 2 * axis.x * axis.y;
    return float4(stokes.x, cosine * stokes.y + sine * stokes.z, -sine * stokes.y + cosine * stokes.z, stokes.w);
}
/// Express a Stokes vector (or covector) in a frame whose x axis is turned by angle radians from x toward y.
float4 RotateWaveStokes(float4 stokes, float angle)
{
    return RotateWaveStokesToAxis(stokes, float2(cos(angle), sin(angle)));
}
/// Intensity of `stokes` behind an ideal linear polarizer whose axis is at angle radians from x toward y; clamped at
/// zero so that rounding never transmits negative power.
float ApplyWaveLinearPolarizer(float4 stokes, float angle)
{
    return max(0.5 * (stokes.x + cos(2 * angle) * stokes.y + sin(2 * angle) * stokes.z), 0.0);
}
/// The fully polarized Stokes vector of unit intensity whose ellipse has its major axis along the frame's x axis and
/// the ellipticity angle `ellipticity` radians, in [-pi/4, pi/4]: (1, cos 2chi, 0, sin 2chi). Positive angles are
/// right-handed; zero is linear polarization along x, and pi/4 right-circular polarization.
float4 MakeWaveEllipticalStokes(float ellipticity)
{
    return float4(1, cos(2 * ellipticity), 0, sin(2 * ellipticity));
}
/// The Stokes vector `stokes` behind an ideal quarter-wave linear retarder whose fast axis is the frame's x axis: the
/// Mueller matrix [[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 0, 1], [0, 0, -1, 0]] of the y component's quarter-wave delay.
/// Linear polarization at 45 degrees from the fast axis, (1, 0, 1, 0), leaves left-circular, (1, 0, 0, -1).
float4 ApplyWaveQuarterWaveRetarder(float4 stokes)
{
    return float4(stokes.x, stokes.y, stokes.w, -stokes.z);
}
/// The covector `covector` of a measurement behind the quarter-wave retarder of ApplyWaveQuarterWaveRetarder, carried
/// backward through it: the transposed Mueller matrix, (c0, c1, -c3, c2).
float4 ApplyWaveQuarterWaveRetarderToCovector(float4 covector)
{
    return float4(covector.x, covector.y, -covector.w, covector.z);
}
/// Square root on the principal branch whose real part is nonnegative; a negative real number, either sign of zero
/// imaginary part, has the positive imaginary root. Recovers the smaller component from 2 real imaginary = value.y.
float2 ComputeWavePrincipalSquareRoot(float2 value)
{
    float magnitude = length(value);
    if (magnitude == 0)
        return float2(0, 0);
    if (value.x >= 0)
    {
        float real = sqrt((magnitude + value.x) * 0.5);
        return float2(real, value.y / (2 * real));
    }
    float imaginary = sqrt((magnitude - value.x) * 0.5);
    imaginary = value.y < 0 ? -imaginary : imaginary;
    return float2(value.y / (2 * imaginary), imaginary);
}
/// numerator / denominator, or zero for a zero denominator: a zero relative index has no transmitted wave.
float2 DivideWavePolarizationField(float2 numerator, float2 denominator)
{
    float squaredMagnitude = dot(denominator, denominator);
    if (squaredMagnitude <= 0)
        return float2(0, 0);
    return MultiplyWaveField(numerator, float2(denominator.x, -denominator.y)) / squaredMagnitude;
}
/// cos_t of an interface with relative index eta at the clamped incident cosine: the principal square root of
/// 1 - sin_i^2 / eta^2, whose real part is nonnegative.
float2 ComputeWaveTransmittedCosine(float clampedCosine, float2 eta)
{
    float2 sineOverEtaSquared =
        DivideWavePolarizationField(float2(1 - clampedCosine * clampedCosine, 0), MultiplyWaveField(eta, eta));
    return ComputeWavePrincipalSquareRoot(float2(1, 0) - sineOverEtaSquared);
}
/// The power transmittances (x = T_s, y = T_p) of an interface with relative index eta at the clamped incident cosine,
/// divided by WAVE_POLARIZATION_TRANSMITTANCE_SCALE cos_i: 1 - |r|^2 = 4 Re(u conj(v)) / |u + v|^2 for
/// r = (u - v) / (u + v), so T_s = 4 cos_i Re(eta cos_t) / |cos_i + eta cos_t|^2 and
/// T_p = 4 cos_i Re(eta conj(cos_t)) / |eta cos_i + cos_t|^2. Unlike 1 - R, this does not cancel towards grazing
/// incidence, and the removed factor cos_i keeps the ratio T_p / T_s finite at grazing incidence itself. Zero for no
/// transmitted wave (total internal reflection or a zero index).
float2 ComputeWaveReducedTransmittances(float clampedCosine, float2 eta)
{
    float2 transmittedCosine = ComputeWaveTransmittedCosine(clampedCosine, eta);
    float2 etaTransmittedCosine = MultiplyWaveField(eta, transmittedCosine);
    float2 perpendicularSum = float2(clampedCosine + etaTransmittedCosine.x, etaTransmittedCosine.y);
    float2 parallelSum = eta * clampedCosine + transmittedCosine;
    float perpendicularDenominator = dot(perpendicularSum, perpendicularSum);
    float parallelDenominator = dot(parallelSum, parallelSum);
    float perpendicular = perpendicularDenominator > 0 ? etaTransmittedCosine.x / perpendicularDenominator : 0;
    float parallel = parallelDenominator > 0 ? dot(eta, transmittedCosine) / parallelDenominator : 0;
    return float2(max(perpendicular, 0.0), max(parallel, 0.0));
}
/// The complex amplitude reflection coefficients (f_ss.xy, f_pp.xy) of an interface with relative index eta = n + i
/// kappa at the cosine between the incident direction and the interface normal (clamped to [0, 1]):
/// f_ss = (cos i - eta cos t) / (cos i + eta cos t), f_pp = (eta cos i - cos t) / (eta cos i + cos t). Total internal
/// reflection of a real eta below one has |f| = 1 and a retardance.
float4 ComputeWaveFresnelCoefficients(float cosine, float2 eta)
{
    float clampedCosine = clamp(cosine, 0.0, 1.0);
    float2 incidentCosine = float2(clampedCosine, 0);
    float2 transmittedCosine = ComputeWaveTransmittedCosine(clampedCosine, eta);
    float2 etaTransmittedCosine = MultiplyWaveField(eta, transmittedCosine);
    float2 etaIncidentCosine = MultiplyWaveField(eta, incidentCosine);
    float2 perpendicular =
        DivideWavePolarizationField(incidentCosine - etaTransmittedCosine, incidentCosine + etaTransmittedCosine);
    float2 parallel =
        DivideWavePolarizationField(etaIncidentCosine - transmittedCosine, etaIncidentCosine + transmittedCosine);
    return float4(perpendicular, parallel);
}
/// Eq. (29)'s Fresnel Mueller matrix of coefficients (f_ss.xy, f_pp.xy) applied to a Stokes vector in the s/p frame
/// (x = p, y = s): m00 = (|f_pp|^2 + |f_ss|^2) / 2, m01 = (|f_pp|^2 - |f_ss|^2) / 2, m22 + i m23 = f_ss conj(f_pp).
float4 ApplyWaveFresnelMueller(float4 coefficients, float4 stokes)
{
    float perpendicularSquared = dot(coefficients.xy, coefficients.xy);
    float parallelSquared = dot(coefficients.zw, coefficients.zw);
    float m00 = 0.5 * (parallelSquared + perpendicularSquared);
    float m01 = 0.5 * (parallelSquared - perpendicularSquared);
    float2 cross = MultiplyWaveField(coefficients.xy, float2(coefficients.z, -coefficients.w));
    return float4(m00 * stokes.x + m01 * stokes.y,
                  m01 * stokes.x + m00 * stokes.y,
                  cross.x * stokes.z + cross.y * stokes.w,
                  -cross.y * stokes.z + cross.x * stokes.w);
}
/// A Mueller matrix of the form [[a, b, 0, 0], [b, a, 0, 0], [0, 0, c, d], [0, 0, -d, c]] divided by a: (1, b / a,
/// c / a, d / a). A nonpositive or nonfinite a gives the identity, (1, 0, 1, 0).
float4 NormalizeWaveMueller(float a, float b, float c, float d)
{
    if ((a > 0) == false || isfinite(a) == false)
        return float4(1, 0, 1, 0);
    return float4(1, b / a, c / a, d / a);
}
/// The normalized Mueller matrix of a reflection with Fresnel coefficients (f_ss.xy, f_pp.xy).
float4 MakeWaveReflectionMueller(float4 coefficients)
{
    float perpendicularSquared = dot(coefficients.xy, coefficients.xy);
    float parallelSquared = dot(coefficients.zw, coefficients.zw);
    float2 cross = MultiplyWaveField(coefficients.xy, float2(coefficients.z, -coefficients.w));
    return NormalizeWaveMueller(0.5 * (parallelSquared + perpendicularSquared),
                                0.5 * (parallelSquared - perpendicularSquared),
                                cross.x,
                                cross.y);
}
/// The normalized Mueller matrix of a conductor (or any absorbing interface) of complex relative index eta at the
/// cosine between the incident direction and the (micro)surface normal.
float4 MakeWaveConductorMueller(float cosine, float2 eta)
{
    return MakeWaveReflectionMueller(ComputeWaveFresnelCoefficients(cosine, eta));
}
/// The normalized Mueller matrix of a smooth glass event (dielectric.slang's SampleDielectric) with index eta: a
/// solid interface (isThin false), seen from inside when isViewerInside, or a thin slab, whose incoherent internal
/// reflections keep the coherent cross term of every order, f_ss f_pp [1 + T_s T_p / (1 - R_s R_p)] for reflection and
/// T_s T_p / (1 - R_s R_p) for transmission. cosine is that of the camera path's direction at the side it arrives on;
/// Fresnel reflection and power transmission are reciprocal, so it is also the light's. Transmission uses the reduced
/// transmittances of ComputeWaveReducedTransmittances, so it reaches its limit at grazing incidence; a transmission
/// without a transmitted wave (total internal reflection) is the identity, which no path samples.
float4 MakeWaveDielectricMueller(float cosine, float eta, bool isThin, bool isViewerInside, bool isReflected)
{
    float relativeEta = isThin == false && isViewerInside == true ? 1 / eta : eta;
    float4 coefficients = ComputeWaveFresnelCoefficients(cosine, float2(relativeEta, 0));
    if (isThin == false && isReflected == true)
        return MakeWaveReflectionMueller(coefficients);
    // Every transmitted term below carries the factor WAVE_POLARIZATION_TRANSMITTANCE_SCALE cos_i of the
    // transmittances, which the normalization removes.
    float clampedCosine = clamp(cosine, 0.0, 1.0);
    float2 reduced = ComputeWaveReducedTransmittances(clampedCosine, float2(relativeEta, 0));
    if (isThin == false)
        return NormalizeWaveMueller(0.5 * (reduced.y + reduced.x),
                                    0.5 * (reduced.y - reduced.x),
                                    sqrt(reduced.x * reduced.y),
                                    0);
    float perpendicularTransmittance = WAVE_POLARIZATION_TRANSMITTANCE_SCALE * clampedCosine * reduced.x;
    float parallelTransmittance = WAVE_POLARIZATION_TRANSMITTANCE_SCALE * clampedCosine * reduced.y;
    // 1 - R_s R_p, and T_s T_p / (1 - R_s R_p), both divided by WAVE_POLARIZATION_TRANSMITTANCE_SCALE cos_i.
    float reducedSeries = reduced.x + reduced.y - perpendicularTransmittance * reduced.y;
    float reducedCrossTransmittance = reducedSeries > 0 ? reduced.x * reduced.y / reducedSeries : 0;
    if (isReflected == true)
    {
        float perpendicularReflectance = dot(coefficients.xy, coefficients.xy);
        float parallelReflectance = dot(coefficients.zw, coefficients.zw);
        float2 cross = MultiplyWaveField(coefficients.xy, float2(coefficients.z, -coefficients.w));
        float crossTransmittance = WAVE_POLARIZATION_TRANSMITTANCE_SCALE * clampedCosine * reducedCrossTransmittance;
        float perpendicular = 2 * perpendicularReflectance / (1 + perpendicularReflectance);
        float parallel = 2 * parallelReflectance / (1 + parallelReflectance);
        return NormalizeWaveMueller(0.5 * (parallel + perpendicular),
                                    0.5 * (parallel - perpendicular),
                                    cross.x * (1 + crossTransmittance),
                                    cross.y * (1 + crossTransmittance));
    }
    // T / (1 + R) = T / (2 - T), divided by WAVE_POLARIZATION_TRANSMITTANCE_SCALE cos_i.
    float perpendicular = reduced.x / (2 - perpendicularTransmittance);
    float parallel = reduced.y / (2 - parallelTransmittance);
    return NormalizeWaveMueller(0.5 * (parallel + perpendicular),
                                0.5 * (parallel - perpendicular),
                                reducedCrossTransmittance,
                                0);
}
/// Gulbrandsen's complex index (n, kappa) of normal reflectance `reflectance` with edge tint g = r, for materials
/// that declare a reflectance rather than an index (Ole Gulbrandsen, "Artist Friendly Metallic Fresnel", JCGT 3(4),
/// 2014; the steinberg-physical-optics template's conversion). Reflectance is clamped to
/// [0, WAVE_POLARIZATION_MAXIMUM_REFLECTANCE].
float2 ConvertWaveReflectanceToIndex(float reflectance)
{
    float r = clamp(reflectance, 0.0, WAVE_POLARIZATION_MAXIMUM_REFLECTANCE);
    float rootReflectance = sqrt(r);
    float minimumIndex = (1 - r) / (1 + r);
    float maximumIndex = (1 + rootReflectance) / (1 - rootReflectance);
    float n = r * minimumIndex + (1 - r) * maximumIndex;
    float extinctionSquared = ((n + 1) * (n + 1) * r - (n - 1) * (n - 1)) / (1 - r);
    return float2(n, sqrt(max(extinctionSquared, 0.0)));
}
/// The measurement of a camera ray whose light travels along propagationWorld: an ideal linear analyzer, (1/2, 1/2,
/// 0, 0) along analyzerAxisWorld projected across the propagation, when hasAnalyzer; otherwise the unpolarized sensor
/// (1, 0, 0, 0), whose frame axis is immaterial. An analyzer axis along the propagation has no transverse orientation:
/// the analyzer averaged over its orientations, (1/2, 0, 0, 0), whose frame axis is immaterial too.
WavePolarization MakeWaveSensorPolarization(float3 propagationWorld, float3 analyzerAxisWorld, bool hasAnalyzer)
{
    WavePolarization result;
    result.PropagationWorld = propagationWorld;
    result.AxisWorld = MakeWavePolarizationAxis(propagationWorld, analyzerAxisWorld);
    float3 projectedWorld = ProjectWavePolarizationAxis(propagationWorld, analyzerAxisWorld);
    if (hasAnalyzer == false)
        result.Covector = float4(1, 0, 0, 0);
    else if (dot(projectedWorld, projectedWorld) > WAVE_POLARIZATION_PARALLEL_SINE_SQUARED)
        result.Covector = float4(0.5, 0.5, 0, 0);
    else
        result.Covector = float4(0.5, 0, 0, 0);
    return result;
}
/// The measurement of a camera ray whose light travels along propagationWorld behind an ideal elliptical analyzer: a
/// quarter-wave retarder (ApplyWaveQuarterWaveRetarder) whose fast axis is analyzerAxisWorld projected across the
/// propagation, followed by an ideal linear polarizer turned by `ellipticity` radians from that axis toward
/// cross(propagation, axis). It transmits the state of MakeWaveEllipticalStokes(ellipticity) fully and its orthogonal
/// state not at all: zero is MakeWaveSensorPolarization's linear analyzer, pi/4 a right-circular and -pi/4 a
/// left-circular analyzer. The covector is (1/2) (1, cos 2chi, 0, sin 2chi) in the frame whose x is the axis. An axis
/// along the propagation measures the analyzer averaged over its orientations, (1/2) (1, 0, 0, sin 2chi).
WavePolarization
MakeWaveEllipticalSensorPolarization(float3 propagationWorld, float3 analyzerAxisWorld, float ellipticity)
{
    WavePolarization result;
    result.PropagationWorld = propagationWorld;
    result.AxisWorld = MakeWavePolarizationAxis(propagationWorld, analyzerAxisWorld);
    float3 projectedWorld = ProjectWavePolarizationAxis(propagationWorld, analyzerAxisWorld);
    float4 linearAnalyzer = float4(1, cos(2 * ellipticity), sin(2 * ellipticity), 0) * 0.5;
    // An axis along the propagation: the analyzer averaged over its orientations keeps only its circular part.
    if (dot(projectedWorld, projectedWorld) <= WAVE_POLARIZATION_PARALLEL_SINE_SQUARED)
        result.Covector = float4(0.5, 0, 0, linearAnalyzer.z);
    else
        result.Covector = ApplyWaveQuarterWaveRetarderToCovector(linearAnalyzer);
    return result;
}
/// Scatter the measurement backward through one event at which light travelling along incidentWorld leaves along the
/// state's propagation. The plane of incidence holds incidentWorld and normalWorld (the microsurface normal); when
/// they are parallel it holds both propagations, and when those are parallel too the frame's y axis is kept as s.
/// mueller is a normalized (1, b, c, d) Mueller matrix (NormalizeWaveMueller) in the s/p frames, and
/// polarizingWeight in [0, 1] is the fraction of the event's scalar value that it describes; the rest is ideally
/// depolarizing. The scalar throughput carries the event's value, which this leaves unchanged when the covector is
/// (1, 0, 0, 0) and the light is unpolarized.
void ScatterWavePolarization(inout WavePolarization inoutState,
                             float3 incidentWorld,
                             float3 normalWorld,
                             float4 mueller,
                             float polarizingWeight)
{
    float3 axisYWorld = cross(inoutState.PropagationWorld, inoutState.AxisWorld);
    float3 perpendicularWorld = cross(incidentWorld, normalWorld);
    if (dot(perpendicularWorld, perpendicularWorld) <= WAVE_POLARIZATION_PARALLEL_SINE_SQUARED)
        perpendicularWorld = cross(incidentWorld, inoutState.PropagationWorld);
    if (dot(perpendicularWorld, perpendicularWorld) <= WAVE_POLARIZATION_PARALLEL_SINE_SQUARED)
        perpendicularWorld = axisYWorld;
    perpendicularWorld = normalize(perpendicularWorld);
    float3 parallelOutWorld = cross(perpendicularWorld, inoutState.PropagationWorld);
    float4 covector =
        RotateWaveStokesToAxis(inoutState.Covector,
                               float2(dot(parallelOutWorld, inoutState.AxisWorld), dot(parallelOutWorld, axisYWorld)));
    float weight = clamp(polarizingWeight, 0.0, 1.0);
    float4 polarized = float4(covector.x + mueller.y * covector.y,
                              mueller.y * covector.x + covector.y,
                              mueller.z * covector.z - mueller.w * covector.w,
                              mueller.w * covector.z + mueller.z * covector.w);
    inoutState.Covector = polarized * weight + float4(covector.x * (1 - weight), 0, 0, 0);
    inoutState.AxisWorld = normalize(cross(perpendicularWorld, incidentWorld));
    inoutState.PropagationWorld = incidentWorld;
}
/// The complex conjugate of a field.
float2 ConjugateWavePolarizationField(float2 value)
{
    return float2(value.x, -value.y);
}
/// A coherent Jones matrix [[Isotropic + Linear, Diagonal + Rotation], [Diagonal - Rotation, Isotropic - Linear]] of
/// exp(-i k r) fields in a transverse frame (WaveJonesMatrix in wave_polarization.h).
struct WaveJonesMatrix
{
    float2 Isotropic;
    float2 Linear;
    float2 Diagonal;
    float2 Rotation;
};
/// Scatter the measurement through a connection whose Jones matrix `jones` is expressed in the frame (axisXWorld,
/// cross(propagation, axisXWorld)) of the state's propagation (ScatterWaveJonesPolarization in wave_polarization.cpp):
/// the covector becomes J^H Gamma J divided by the matrix's power |Isotropic|^2 + |Linear|^2 + |Diagonal|^2 +
/// |Rotation|^2, which this returns. A power that is not positive and finite returns zero and leaves the state.
float ScatterWaveJonesPolarization(inout WavePolarization inoutState, WaveJonesMatrix jones, float3 axisXWorld)
{
    float power = dot(jones.Isotropic, jones.Isotropic) + dot(jones.Linear, jones.Linear) +
                  dot(jones.Diagonal, jones.Diagonal) + dot(jones.Rotation, jones.Rotation);
    if ((power > 0) == false || isfinite(power) == false)
        return 0;
    float3 axisWorld = MakeWavePolarizationAxis(inoutState.PropagationWorld, axisXWorld);
    float3 stateYWorld = cross(inoutState.PropagationWorld, inoutState.AxisWorld);
    float4 covector = RotateWaveStokesToAxis(inoutState.Covector,
                                             float2(dot(axisWorld, inoutState.AxisWorld), dot(axisWorld, stateYWorld)));
    // The operators' exp(-i k r) fields are the conjugates of the exp(+i k r) fields of the Stokes convention.
    float2 first = ConjugateWavePolarizationField(jones.Isotropic + jones.Linear);
    float2 upper = ConjugateWavePolarizationField(jones.Diagonal + jones.Rotation);
    float2 lower = ConjugateWavePolarizationField(jones.Diagonal - jones.Rotation);
    float2 last = ConjugateWavePolarizationField(jones.Isotropic - jones.Linear);
    float topLeft = covector.x + covector.y;
    float bottomRight = covector.x - covector.y;
    float2 offDiagonal = covector.zw;
    float2 productTopLeft = first * topLeft + MultiplyWaveField(offDiagonal, lower);
    float2 productTopRight = upper * topLeft + MultiplyWaveField(offDiagonal, last);
    float2 productBottomLeft =
        MultiplyWaveField(ConjugateWavePolarizationField(offDiagonal), first) + lower * bottomRight;
    float2 productBottomRight =
        MultiplyWaveField(ConjugateWavePolarizationField(offDiagonal), upper) + last * bottomRight;
    float resultTopLeft = (MultiplyWaveField(ConjugateWavePolarizationField(first), productTopLeft) +
                           MultiplyWaveField(ConjugateWavePolarizationField(lower), productBottomLeft))
                              .x;
    float2 resultTopRight = MultiplyWaveField(ConjugateWavePolarizationField(first), productTopRight) +
                            MultiplyWaveField(ConjugateWavePolarizationField(lower), productBottomRight);
    float resultBottomRight = (MultiplyWaveField(ConjugateWavePolarizationField(upper), productTopRight) +
                               MultiplyWaveField(ConjugateWavePolarizationField(last), productBottomRight))
                                  .x;
    inoutState.Covector = float4(0.5 * (resultTopLeft + resultBottomRight),
                                 0.5 * (resultTopLeft - resultBottomRight),
                                 resultTopRight.x,
                                 resultTopRight.y) /
                          power;
    inoutState.AxisWorld = axisWorld;
    return power;
}
/// The declared phase model of a volume scattering event, in a medium or along a subsurface path
/// (render-graph-authoring.md, "Phase matrices of volume events"). The values are LUDUS_WAVE_PHASE_MODEL_* in
/// wave_polarization_layout.h, which the CPU twin and host parity tests read.
enum WavePhaseModel : uint
{
    Depolarizing = LUDUS_WAVE_PHASE_MODEL_DEPOLARIZING, ///< Isotropic phase function and an ideal depolarizer.
    Rayleigh = LUDUS_WAVE_PHASE_MODEL_RAYLEIGH,         ///< Rayleigh scattering by small, optically isotropic spheres.
};
/// The isotropic phase function: 1 / (4 pi) per steradian.
static const float WAVE_ISOTROPIC_PHASE = 0.25 * INV_PI;
/// 3 / (16 pi) per steradian: normalizes Rayleigh's (1 + cos^2 theta) to one over the sphere.
static const float WAVE_RAYLEIGH_PHASE_SCALE = 0.1875 * INV_PI;
/// The phase function of `model` per steradian at the cosine of the scattering angle, the angle between the incident
/// and the scattered propagation: the first element of its phase matrix, normalized to one over the sphere. It is the
/// unpolarized value that a volume event's scalar throughput carries.
float EvaluateWavePhase(WavePhaseModel model, float cosine)
{
    if (model == WavePhaseModel::Rayleigh)
        return WAVE_RAYLEIGH_PHASE_SCALE * (1 + cosine * cosine);
    return WAVE_ISOTROPIC_PHASE;
}
/// The normalized Mueller matrix (1, b, c, d) (NormalizeWaveMueller) of `model` at the cosine mu of the scattering
/// angle, in the s/p frames of the scattering plane. Rayleigh's phase matrix is proportional to [[1 + mu^2, mu^2 - 1,
/// 0, 0], [mu^2 - 1, 1 + mu^2, 0, 0], [0, 0, 2 mu, 0], [0, 0, 0, 2 mu]] (wave_polarization.cpp owns the attribution),
/// so b = (mu^2 - 1) / (1 + mu^2), c = 2 mu / (1 + mu^2) and d = 0: unpolarized light scattered at 90 degrees is
/// polarized across the scattering plane. The depolarizer has no polarizing part, and its matrix is the identity (1, 0,
/// 1, 0), which ScatterWavePhasePolarization weights by zero.
float4 MakeWavePhaseMueller(WavePhaseModel model, float cosine)
{
    if (model != WavePhaseModel::Rayleigh)
        return float4(1, 0, 1, 0);
    float cosineSquared = cosine * cosine;
    return NormalizeWaveMueller(1 + cosineSquared, cosineSquared - 1, 2 * cosine, 0);
}
/// Scatter the measurement backward through a volume event of `model` at which light travelling along incidentWorld
/// leaves along the state's propagation. The scattering plane holds both propagations: its s axis is
/// normalize(cross(incidentWorld, propagation)) and its p axes are cross(s, propagation) on each side, as at a surface
/// event. In exact forward and backward scattering the plane is undefined and the frame's y axis is kept as s; the
/// Rayleigh matrix there is diag(1, 1, +-1, +-1), the same for every s. Depolarizing leaves (c0, 0, 0, 0), as the
/// depolarized share of a surface event does. The scalar throughput carries EvaluateWavePhase, which this leaves
/// unchanged when the covector is (1, 0, 0, 0) and the light is unpolarized.
void ScatterWavePhasePolarization(inout WavePolarization inoutState, float3 incidentWorld, WavePhaseModel model)
{
    float cosine = clamp(dot(incidentWorld, inoutState.PropagationWorld), -1.0, 1.0);
    float polarizingWeight = model == WavePhaseModel::Rayleigh ? 1.0 : 0.0;
    ScatterWavePolarization(inoutState,
                            incidentWorld,
                            inoutState.PropagationWorld,
                            MakeWavePhaseMueller(model, cosine),
                            polarizingWeight);
}
/// The measured fraction of unpolarized light of unit intensity arriving along the state's propagation.
float MeasureWaveUnpolarized(WavePolarization state)
{
    return max(state.Covector.x, 0.0);
}
/// The measured fraction of unpolarized light of unit intensity that passed an ideal linear polarizer whose axis is
/// axisWorld, projected across the state's propagation: (1/2) c . (1, cos 2 theta, sin 2 theta, 0). An axis along the
/// propagation has no transverse orientation: the polarizer averaged over its orientations, (1/2) c0, which is the
/// limit wherever one exists (for every measurement without a linear part).
float MeasureWaveLinearPolarizer(WavePolarization state, float3 axisWorld)
{
    float3 projectedWorld = ProjectWavePolarizationAxis(state.PropagationWorld, axisWorld);
    float lengthSquared = dot(projectedWorld, projectedWorld);
    if (lengthSquared <= WAVE_POLARIZATION_PARALLEL_SINE_SQUARED)
        return max(0.5 * state.Covector.x, 0.0);
    float x = dot(projectedWorld, state.AxisWorld);
    float y = dot(projectedWorld, cross(state.PropagationWorld, state.AxisWorld));
    float4 stokes = float4(1, (x * x - y * y) / lengthSquared, 2 * x * y / lengthSquared, 0) * 0.5;
    return max(dot(state.Covector, stokes), 0.0);
}
/// The retardance in radians of a uniform uniaxial birefringent plate for light travelling along propagationWorld
/// through it: k d (q_e - q_o), where q_o and q_e are the normal components of the ordinary and extraordinary wave
/// vectors in units of the vacuum wavenumber k (Steinberg 2019, "Analytic Spectral Integration of Birefringence-Induced
/// Iridescence", Eq. (2), for a vacuum outside the plate), and wavenumberThickness is k d. normalWorld is the plate's
/// unit normal (either side), opticAxisWorld its unit optic axis and indices (ordinary, extraordinary) its refractive
/// indices. Positive when the extraordinary wave lags; zero for equal indices and along the optic axis.
float ComputeWavePlateRetardance(float3 propagationWorld,
                                 float3 normalWorld,
                                 float3 opticAxisWorld,
                                 float2 indices,
                                 float wavenumberThickness)
{
    float cosine = dot(propagationWorld, normalWorld);
    float3 forwardWorld = cosine < 0 ? -normalWorld : normalWorld;
    float3 tangentialWorld = propagationWorld - forwardWorld * dot(propagationWorld, forwardWorld);
    float tangentialSquared = dot(tangentialWorld, tangentialWorld);
    float ordinaryPermittivity = indices.x * indices.x;
    float extraordinaryPermittivity = indices.y * indices.y;
    float anisotropy = extraordinaryPermittivity - ordinaryPermittivity;
    float axisNormal = dot(opticAxisWorld, forwardWorld);
    float axisTangential = dot(opticAxisWorld, tangentialWorld);
    float ordinary = sqrt(max(ordinaryPermittivity - tangentialSquared, 0.0));
    float denominator = ordinaryPermittivity + anisotropy * axisNormal * axisNormal;
    float discriminant = ordinaryPermittivity * ((extraordinaryPermittivity - tangentialSquared) * denominator -
                                                 anisotropy * axisTangential * axisTangential);
    float extraordinary = (sqrt(max(discriminant, 0.0)) - anisotropy * axisNormal * axisTangential) / denominator;
    return wavenumberThickness * (extraordinary - ordinary);
}
/// Scatter the measurement backward through a uniform uniaxial birefringent plate in front of the sensor, with the
/// parameters of ComputeWavePlateRetardance: an ideal linear retarder whose eigenpolarizations, across the state's
/// propagation, are the ordinary wave's (perpendicular to the optic axis, the frame's new x axis) and the extraordinary
/// wave's, and whose retardance is ComputeWavePlateRetardance. In that frame its Mueller matrix is the normalized
/// (1, 0, cos delta, sin delta) of NormalizeWaveMueller, the extraordinary component's phase relative to the
/// ordinary's. The faces' Fresnel transmission and internal reflections are omitted (render-graph-authoring.md,
/// "Birefringent plate"); the state's propagation is unchanged.
void ApplyWaveBirefringentPlate(inout WavePolarization inoutState,
                                float3 normalWorld,
                                float3 opticAxisWorld,
                                float2 indices,
                                float wavenumberThickness)
{
    float retardance = ComputeWavePlateRetardance(inoutState.PropagationWorld,
                                                  normalWorld,
                                                  opticAxisWorld,
                                                  indices,
                                                  wavenumberThickness);
    float3 ordinaryWorld =
        MakeWavePolarizationAxis(inoutState.PropagationWorld, cross(inoutState.PropagationWorld, opticAxisWorld));
    float3 axisYWorld = cross(inoutState.PropagationWorld, inoutState.AxisWorld);
    float4 covector =
        RotateWaveStokesToAxis(inoutState.Covector,
                               float2(dot(ordinaryWorld, inoutState.AxisWorld), dot(ordinaryWorld, axisYWorld)));
    float cosine = cos(retardance);
    float sine = sin(retardance);
    inoutState.Covector = float4(covector.x,
                                 covector.y,
                                 cosine * covector.z - sine * covector.w,
                                 sine * covector.z + cosine * covector.w);
    inoutState.AxisWorld = ordinaryWorld;
}
/// The measured fraction of unpolarized light of unit intensity that passed an ideal elliptical polarizer, which
/// transmits the state of MakeWaveEllipticalStokes(ellipticity) in the frame whose x is axisWorld projected across the
/// state's propagation (the direction the light leaves the polarizer in): (1/2) c . (1, cos 2chi, 0, sin 2chi) after
/// the covector turns into that frame. Zero ellipticity is MeasureWaveLinearPolarizer, and +-pi/4 is right- or
/// left-circular whatever the axis. An axis along the propagation has no transverse orientation: the polarizer
/// averaged over its orientations, (1/2) (c0 + sin 2chi c3), which keeps only its circular part.
float MeasureWaveEllipticalPolarizer(WavePolarization state, float3 axisWorld, float ellipticity)
{
    float3 projectedWorld = ProjectWavePolarizationAxis(state.PropagationWorld, axisWorld);
    float lengthSquared = dot(projectedWorld, projectedWorld);
    if (lengthSquared <= WAVE_POLARIZATION_PARALLEL_SINE_SQUARED)
        return max(0.5 * (state.Covector.x + sin(2 * ellipticity) * state.Covector.w), 0.0);
    float2 axis = float2(dot(projectedWorld, state.AxisWorld),
                         dot(projectedWorld, cross(state.PropagationWorld, state.AxisWorld))) /
                  sqrt(lengthSquared);
    float4 covector = RotateWaveStokesToAxis(state.Covector, axis);
    return max(0.5 * dot(covector, MakeWaveEllipticalStokes(ellipticity)), 0.0);
}
