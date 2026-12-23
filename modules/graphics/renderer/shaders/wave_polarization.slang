// Generated from wave_polarization.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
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
#include "math.slang"
#include "complex.slang"
#include "double_float.slang"
#include "wave_field.slang"
#include "wave_polarization_layout.h"
#line 26 "wave_polarization.lusl"
static const float WAVE_POLARIZATION_MAXIMUM_REFLECTANCE = 0.99f;
#line 29 "wave_polarization.lusl"
static const float WAVE_POLARIZATION_PARALLEL_SINE_SQUARED = 1e-10f;
#line 31 "wave_polarization.lusl"
static const float WAVE_POLARIZATION_HELPER_COSINE = 0.9f;
#line 34 "wave_polarization.lusl"
static const float WAVE_POLARIZATION_TRANSMITTANCE_SCALE = 4.0f;
#line 37 "wave_polarization.lusl"
struct WavePolarization
{
    float4 Covector;
    float3 AxisWorld;
    float3 PropagationWorld;
};
#line 44 "wave_polarization.lusl"
float3 ProjectWavePolarizationAxis(float3 directionWorld, float3 axisWorld)
{
    return axisWorld - (directionWorld * dot(axisWorld, directionWorld));
}
#line 50 "wave_polarization.lusl"
float3 MakeWavePolarizationAxis(float3 directionWorld, float3 axisWorld)
{
    float3 projectedWorld = ProjectWavePolarizationAxis(directionWorld, axisWorld);
    float lengthSquared = dot(projectedWorld, projectedWorld);
    if (lengthSquared > WAVE_POLARIZATION_PARALLEL_SINE_SQUARED)
    {
#line 55 "wave_polarization.lusl"
        return projectedWorld / sqrt(lengthSquared);
    }
#line 56 "wave_polarization.lusl"
    float3 helperWorld = (abs(directionWorld.y) < WAVE_POLARIZATION_HELPER_COSINE) ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
    return normalize(cross(helperWorld, directionWorld));
}
#line 61 "wave_polarization.lusl"
float4 RotateWaveStokesToAxis(float4 stokes, float2 axis)
{
    float cosine = (axis.x * axis.x) - (axis.y * axis.y);
    float sine = (2.0f * axis.x) * axis.y;
    return float4(stokes.x, (cosine * stokes.y) + (sine * stokes.z), ((-sine) * stokes.y) + (cosine * stokes.z), stokes.w);
}
#line 68 "wave_polarization.lusl"
float4 RotateWaveStokes(float4 stokes, float angle)
{
    return RotateWaveStokesToAxis(stokes, float2(cos(angle), sin(angle)));
}
#line 74 "wave_polarization.lusl"
float ApplyWaveLinearPolarizer(float4 stokes, float angle)
{
    return max(0.5f * ((stokes.x + (cos(2.0f * angle) * stokes.y)) + (sin(2.0f * angle) * stokes.z)), 0.0f);
}
#line 81 "wave_polarization.lusl"
float4 MakeWaveEllipticalStokes(float ellipticity)
{
    return float4(1.0f, cos(2.0f * ellipticity), 0.0f, sin(2.0f * ellipticity));
}
#line 88 "wave_polarization.lusl"
float4 ApplyWaveQuarterWaveRetarder(float4 stokes)
{
    return float4(stokes.x, stokes.y, stokes.w, -stokes.z);
}
#line 94 "wave_polarization.lusl"
float4 ApplyWaveQuarterWaveRetarderToCovector(float4 covector)
{
    return float4(covector.x, covector.y, -covector.w, covector.z);
}
#line 100 "wave_polarization.lusl"
float2 ComputeWavePrincipalSquareRoot(float2 value)
{
    return PackWaveField(ComputeComplexSquareRoot32(ToWaveComplex(value)));
}
#line 105 "wave_polarization.lusl"
float2 DivideWavePolarizationField(float2 numerator, float2 denominator)
{
    if (all(denominator == float2(0.0f)) == true)
    {
#line 108 "wave_polarization.lusl"
        return float2(0.0f, 0.0f);
    }
#line 109 "wave_polarization.lusl"
    return DivideWaveField(numerator, denominator);
}
#line 113 "wave_polarization.lusl"
float2 ComputeWaveTransmittedCosine(float clampedCosine, float2 eta)
{
    float2 sineOverEtaSquared = DivideWavePolarizationField(float2(1.0f - (clampedCosine * clampedCosine), 0.0f), MultiplyWaveField(eta, eta));
#line 117 "wave_polarization.lusl"
    return ComputeWavePrincipalSquareRoot(float2(1.0f, 0.0f) - sineOverEtaSquared);
}
#line 125 "wave_polarization.lusl"
float2 ComputeWaveReducedTransmittances(float clampedCosine, float2 eta)
{
    float2 transmittedCosine = ComputeWaveTransmittedCosine(clampedCosine, eta);
    float2 etaTransmittedCosine = MultiplyWaveField(eta, transmittedCosine);
    float2 perpendicularSum = float2(clampedCosine + etaTransmittedCosine.x, etaTransmittedCosine.y);
    float2 parallelSum = (eta * clampedCosine) + transmittedCosine;
    float perpendicularDenominator = dot(perpendicularSum, perpendicularSum);
    float parallelDenominator = dot(parallelSum, parallelSum);
    float perpendicular = (perpendicularDenominator > 0.0f) ? (etaTransmittedCosine.x / perpendicularDenominator) : 0.0f;
    float parallel = (parallelDenominator > 0.0f) ? (dot(eta, transmittedCosine) / parallelDenominator) : 0.0f;
    return float2(max(perpendicular, 0.0f), max(parallel, 0.0f));
}
#line 141 "wave_polarization.lusl"
float4 ComputeWaveFresnelCoefficients(float cosine, float2 eta)
{
    float clampedCosine = clamp(cosine, 0.0f, 1.0f);
    float2 incidentCosine = float2(clampedCosine, 0.0f);
    float2 transmittedCosine = ComputeWaveTransmittedCosine(clampedCosine, eta);
    float2 etaTransmittedCosine = MultiplyWaveField(eta, transmittedCosine);
    float2 etaIncidentCosine = MultiplyWaveField(eta, incidentCosine);
    float2 perpendicular = DivideWavePolarizationField(incidentCosine - etaTransmittedCosine, incidentCosine + etaTransmittedCosine);
#line 150 "wave_polarization.lusl"
    float2 parallel = DivideWavePolarizationField(etaIncidentCosine - transmittedCosine, etaIncidentCosine + transmittedCosine);
#line 152 "wave_polarization.lusl"
    return float4(perpendicular, parallel);
}
#line 156 "wave_polarization.lusl"
float4 ApplyWaveFresnelMueller(float4 coefficients, float4 stokes)
{
    float perpendicularSquared = dot(coefficients.xy, coefficients.xy);
    float parallelSquared = dot(coefficients.zw, coefficients.zw);
    float m00 = 0.5f * (parallelSquared + perpendicularSquared);
    float m01 = 0.5f * (parallelSquared - perpendicularSquared);
    float2 cross = MultiplyWaveField(coefficients.xy, PackWaveField(ConjugateComplex32(ToWaveComplex(coefficients.zw))));
#line 164 "wave_polarization.lusl"
    return float4((m00 * stokes.x) + (m01 * stokes.y), (m01 * stokes.x) + (m00 * stokes.y), (cross.x * stokes.z) + (cross.y * stokes.w), ((-cross.y) * stokes.z) + (cross.x * stokes.w));
}
#line 171 "wave_polarization.lusl"
float4 NormalizeWaveMueller(float a, float b, float c, float d)
{
    if (((a > 0.0f) == false) || (IsFiniteBits(a) == false))
    {
#line 174 "wave_polarization.lusl"
        return float4(1.0f, 0.0f, 1.0f, 0.0f);
    }
#line 175 "wave_polarization.lusl"
    return float4(1.0f, b / a, c / a, d / a);
}
#line 178 "wave_polarization.lusl"
float4 MakeWaveReflectionMueller(float4 coefficients)
{
    float perpendicularSquared = dot(coefficients.xy, coefficients.xy);
    float parallelSquared = dot(coefficients.zw, coefficients.zw);
    float2 cross = MultiplyWaveField(coefficients.xy, PackWaveField(ConjugateComplex32(ToWaveComplex(coefficients.zw))));
#line 184 "wave_polarization.lusl"
    return NormalizeWaveMueller(0.5f * (parallelSquared + perpendicularSquared), 0.5f * (parallelSquared - perpendicularSquared), cross.x, cross.y);
}
#line 191 "wave_polarization.lusl"
float4 MakeWaveConductorMueller(float cosine, float2 eta)
{
    return MakeWaveReflectionMueller(ComputeWaveFresnelCoefficients(cosine, eta));
}
#line 202 "wave_polarization.lusl"
float4 MakeWaveDielectricMueller(float cosine, float eta, bool isThin, bool isViewerInside, bool isReflected)
{
    float relativeEta = ((isThin == false) && (isViewerInside == true)) ? (1.0f / eta) : eta;
    float4 coefficients = ComputeWaveFresnelCoefficients(cosine, float2(relativeEta, 0.0f));
    if ((isThin == false) && (isReflected == true))
    {
#line 207 "wave_polarization.lusl"
        return MakeWaveReflectionMueller(coefficients);
    }
#line 210 "wave_polarization.lusl"
    float clampedCosine = clamp(cosine, 0.0f, 1.0f);
    float2 reduced = ComputeWaveReducedTransmittances(clampedCosine, float2(relativeEta, 0.0f));
    if (isThin == false)
    {
#line 213 "wave_polarization.lusl"
        return NormalizeWaveMueller(0.5f * (reduced.y + reduced.x), 0.5f * (reduced.y - reduced.x), sqrt(reduced.x * reduced.y), 0.0f);
    }
#line 217 "wave_polarization.lusl"
    float perpendicularTransmittance = (WAVE_POLARIZATION_TRANSMITTANCE_SCALE * clampedCosine) * reduced.x;
    float parallelTransmittance = (WAVE_POLARIZATION_TRANSMITTANCE_SCALE * clampedCosine) * reduced.y;
#line 220 "wave_polarization.lusl"
    float reducedSeries = (reduced.x + reduced.y) - (perpendicularTransmittance * reduced.y);
    float reducedCrossTransmittance = (reducedSeries > 0.0f) ? ((reduced.x * reduced.y) / reducedSeries) : 0.0f;
    if (isReflected == true)
    {
        float perpendicularReflectance = dot(coefficients.xy, coefficients.xy);
        float parallelReflectance = dot(coefficients.zw, coefficients.zw);
        float2 cross = MultiplyWaveField(coefficients.xy, PackWaveField(ConjugateComplex32(ToWaveComplex(coefficients.zw))));
#line 228 "wave_polarization.lusl"
        float crossTransmittance = (WAVE_POLARIZATION_TRANSMITTANCE_SCALE * clampedCosine) * reducedCrossTransmittance;
        float perpendicular = (2.0f * perpendicularReflectance) / (1.0f + perpendicularReflectance);
        float parallel = (2.0f * parallelReflectance) / (1.0f + parallelReflectance);
        return NormalizeWaveMueller(0.5f * (parallel + perpendicular), 0.5f * (parallel - perpendicular), cross.x * (1.0f + crossTransmittance), cross.y * (1.0f + crossTransmittance));
    }
#line 237 "wave_polarization.lusl"
    float perpendicular = reduced.x / (2.0f - perpendicularTransmittance);
    float parallel = reduced.y / (2.0f - parallelTransmittance);
    return NormalizeWaveMueller(0.5f * (parallel + perpendicular), 0.5f * (parallel - perpendicular), reducedCrossTransmittance, 0.0f);
}
#line 248 "wave_polarization.lusl"
float2 ConvertWaveReflectanceToIndex(float reflectance)
{
    float r = clamp(reflectance, 0.0f, WAVE_POLARIZATION_MAXIMUM_REFLECTANCE);
    float rootReflectance = sqrt(r);
    float minimumIndex = (1.0f - r) / (1.0f + r);
    float maximumIndex = (1.0f + rootReflectance) / (1.0f - rootReflectance);
    float n = (r * minimumIndex) + ((1.0f - r) * maximumIndex);
    float extinctionSquared = ((((n + 1.0f) * (n + 1.0f)) * r) - ((n - 1.0f) * (n - 1.0f))) / (1.0f - r);
    return float2(n, sqrt(max(extinctionSquared, 0.0f)));
}
#line 262 "wave_polarization.lusl"
WavePolarization MakeWaveSensorPolarization(float3 propagationWorld, float3 analyzerAxisWorld, bool hasAnalyzer)
{
    WavePolarization result;
    result.PropagationWorld = propagationWorld;
    result.AxisWorld = MakeWavePolarizationAxis(propagationWorld, analyzerAxisWorld);
    float3 projectedWorld = ProjectWavePolarizationAxis(propagationWorld, analyzerAxisWorld);
    if (hasAnalyzer == false)
    {
#line 269 "wave_polarization.lusl"
        result.Covector = float4(1.0f, 0.0f, 0.0f, 0.0f);
    }
    else
    {
#line 270 "wave_polarization.lusl"
        if (dot(projectedWorld, projectedWorld) > WAVE_POLARIZATION_PARALLEL_SINE_SQUARED)
        {
#line 271 "wave_polarization.lusl"
            result.Covector = float4(0.5f, 0.5f, 0.0f, 0.0f);
        }
        else
        {
#line 273 "wave_polarization.lusl"
            result.Covector = float4(0.5f, 0.0f, 0.0f, 0.0f);
        }
    }
#line 274 "wave_polarization.lusl"
    return result;
}
#line 283 "wave_polarization.lusl"
WavePolarization MakeWaveEllipticalSensorPolarization(float3 propagationWorld, float3 analyzerAxisWorld, float ellipticity)
{
#line 286 "wave_polarization.lusl"
    WavePolarization result;
    result.PropagationWorld = propagationWorld;
    result.AxisWorld = MakeWavePolarizationAxis(propagationWorld, analyzerAxisWorld);
    float3 projectedWorld = ProjectWavePolarizationAxis(propagationWorld, analyzerAxisWorld);
    float4 linearAnalyzer = float4(1.0f, cos(2.0f * ellipticity), sin(2.0f * ellipticity), 0.0f) * 0.5f;
#line 292 "wave_polarization.lusl"
    if (dot(projectedWorld, projectedWorld) <= WAVE_POLARIZATION_PARALLEL_SINE_SQUARED)
    {
#line 293 "wave_polarization.lusl"
        result.Covector = float4(0.5f, 0.0f, 0.0f, linearAnalyzer.z);
    }
    else
    {
#line 295 "wave_polarization.lusl"
        result.Covector = ApplyWaveQuarterWaveRetarderToCovector(linearAnalyzer);
    }
#line 296 "wave_polarization.lusl"
    return result;
}
#line 305 "wave_polarization.lusl"
void ScatterWavePolarization(inout WavePolarization inoutState, float3 incidentWorld, float3 normalWorld, float4 mueller, float polarizingWeight)
{
#line 311 "wave_polarization.lusl"
    float3 axisYWorld = cross(inoutState.PropagationWorld, inoutState.AxisWorld);
    float3 perpendicularWorld = cross(incidentWorld, normalWorld);
    if (dot(perpendicularWorld, perpendicularWorld) <= WAVE_POLARIZATION_PARALLEL_SINE_SQUARED)
    {
#line 314 "wave_polarization.lusl"
        perpendicularWorld = cross(incidentWorld, inoutState.PropagationWorld);
    }
#line 315 "wave_polarization.lusl"
    if (dot(perpendicularWorld, perpendicularWorld) <= WAVE_POLARIZATION_PARALLEL_SINE_SQUARED)
    {
#line 316 "wave_polarization.lusl"
        perpendicularWorld = axisYWorld;
    }
#line 317 "wave_polarization.lusl"
    perpendicularWorld = normalize(perpendicularWorld);
    float3 parallelOutWorld = cross(perpendicularWorld, inoutState.PropagationWorld);
    float4 covector = RotateWaveStokesToAxis(inoutState.Covector, float2(dot(parallelOutWorld, inoutState.AxisWorld), dot(parallelOutWorld, axisYWorld)));
#line 322 "wave_polarization.lusl"
    float weight = clamp(polarizingWeight, 0.0f, 1.0f);
    float4 polarized = float4(covector.x + (mueller.y * covector.y), (mueller.y * covector.x) + covector.y, (mueller.z * covector.z) - (mueller.w * covector.w), (mueller.w * covector.z) + (mueller.z * covector.w));
#line 327 "wave_polarization.lusl"
    inoutState.Covector = (polarized * weight) + float4(covector.x * (1.0f - weight), 0.0f, 0.0f, 0.0f);
    inoutState.AxisWorld = normalize(cross(perpendicularWorld, incidentWorld));
    inoutState.PropagationWorld = incidentWorld;
}
#line 332 "wave_polarization.lusl"
float2 ConjugateWavePolarizationField(float2 value)
{
    return PackWaveField(ConjugateComplex32(ToWaveComplex(value)));
}
#line 338 "wave_polarization.lusl"
struct WaveJonesMatrix
{
    float2 Isotropic;
    float2 Linear;
    float2 Diagonal;
    float2 Rotation;
};
#line 349 "wave_polarization.lusl"
float ScatterWaveJonesPolarization(inout WavePolarization inoutState, WaveJonesMatrix jones, float3 axisXWorld)
{
    float power = ((dot(jones.Isotropic, jones.Isotropic) + dot(jones.Linear, jones.Linear)) + dot(jones.Diagonal, jones.Diagonal)) + dot(jones.Rotation, jones.Rotation);
#line 353 "wave_polarization.lusl"
    if (((power > 0.0f) == false) || (IsFiniteBits(power) == false))
    {
#line 354 "wave_polarization.lusl"
        return 0.0f;
    }
#line 355 "wave_polarization.lusl"
    float3 axisWorld = MakeWavePolarizationAxis(inoutState.PropagationWorld, axisXWorld);
    float3 stateYWorld = cross(inoutState.PropagationWorld, inoutState.AxisWorld);
    float4 covector = RotateWaveStokesToAxis(inoutState.Covector, float2(dot(axisWorld, inoutState.AxisWorld), dot(axisWorld, stateYWorld)));
#line 360 "wave_polarization.lusl"
    float2 first = ConjugateWavePolarizationField(jones.Isotropic + jones.Linear);
    float2 upper = ConjugateWavePolarizationField(jones.Diagonal + jones.Rotation);
    float2 lower = ConjugateWavePolarizationField(jones.Diagonal - jones.Rotation);
    float2 last = ConjugateWavePolarizationField(jones.Isotropic - jones.Linear);
    float topLeft = covector.x + covector.y;
    float bottomRight = covector.x - covector.y;
    float2 offDiagonal = covector.zw;
    float2 productTopLeft = (first * topLeft) + MultiplyWaveField(offDiagonal, lower);
    float2 productTopRight = (upper * topLeft) + MultiplyWaveField(offDiagonal, last);
    float2 productBottomLeft = MultiplyWaveField(ConjugateWavePolarizationField(offDiagonal), first) + (lower * bottomRight);
#line 371 "wave_polarization.lusl"
    float2 productBottomRight = MultiplyWaveField(ConjugateWavePolarizationField(offDiagonal), upper) + (last * bottomRight);
#line 373 "wave_polarization.lusl"
    float resultTopLeft = (MultiplyWaveField(ConjugateWavePolarizationField(first), productTopLeft) + MultiplyWaveField(ConjugateWavePolarizationField(lower), productBottomLeft)).x;
#line 376 "wave_polarization.lusl"
    float2 resultTopRight = MultiplyWaveField(ConjugateWavePolarizationField(first), productTopRight) + MultiplyWaveField(ConjugateWavePolarizationField(lower), productBottomRight);
#line 378 "wave_polarization.lusl"
    float resultBottomRight = (MultiplyWaveField(ConjugateWavePolarizationField(upper), productTopRight) + MultiplyWaveField(ConjugateWavePolarizationField(last), productBottomRight)).x;
#line 381 "wave_polarization.lusl"
    inoutState.Covector = float4(0.5f * (resultTopLeft + resultBottomRight), 0.5f * (resultTopLeft - resultBottomRight), resultTopRight.x, resultTopRight.y) / power;
#line 386 "wave_polarization.lusl"
    inoutState.AxisWorld = axisWorld;
    return power;
}
#line 392 "wave_polarization.lusl"
enum class WavePhaseModel : uint
{
    Depolarizing = 0u,
    Rayleigh = 1u,
};
#line 398 "wave_polarization.lusl"
static const float WAVE_ISOTROPIC_PHASE = 0.25f * INV_PI;
#line 400 "wave_polarization.lusl"
static const float WAVE_RAYLEIGH_PHASE_SCALE = 0.1875f * INV_PI;
#line 404 "wave_polarization.lusl"
float EvaluateWavePhase(WavePhaseModel model, float cosine)
{
    if (model == WavePhaseModel::Rayleigh)
    {
#line 407 "wave_polarization.lusl"
        return WAVE_RAYLEIGH_PHASE_SCALE * (1.0f + (cosine * cosine));
    }
#line 408 "wave_polarization.lusl"
    return WAVE_ISOTROPIC_PHASE;
}
#line 416 "wave_polarization.lusl"
float4 MakeWavePhaseMueller(WavePhaseModel model, float cosine)
{
    if (model != WavePhaseModel::Rayleigh)
    {
#line 419 "wave_polarization.lusl"
        return float4(1.0f, 0.0f, 1.0f, 0.0f);
    }
#line 420 "wave_polarization.lusl"
    float cosineSquared = cosine * cosine;
    return NormalizeWaveMueller(1.0f + cosineSquared, cosineSquared - 1.0f, 2.0f * cosine, 0.0f);
}
#line 430 "wave_polarization.lusl"
void ScatterWavePhasePolarization(inout WavePolarization inoutState, float3 incidentWorld, WavePhaseModel model)
{
    float cosine = clamp(dot(incidentWorld, inoutState.PropagationWorld), -1.0f, 1.0f);
    float polarizingWeight = (model == WavePhaseModel::Rayleigh) ? 1.0f : 0.0f;
    ScatterWavePolarization(inoutState, incidentWorld, inoutState.PropagationWorld, MakeWavePhaseMueller(model, cosine), polarizingWeight);
}
#line 441 "wave_polarization.lusl"
float MeasureWaveUnpolarized(WavePolarization state)
{
    return max(state.Covector.x, 0.0f);
}
#line 449 "wave_polarization.lusl"
float MeasureWaveLinearPolarizer(WavePolarization state, float3 axisWorld)
{
    float3 projectedWorld = ProjectWavePolarizationAxis(state.PropagationWorld, axisWorld);
    float lengthSquared = dot(projectedWorld, projectedWorld);
    if (lengthSquared <= WAVE_POLARIZATION_PARALLEL_SINE_SQUARED)
    {
#line 454 "wave_polarization.lusl"
        return max(0.5f * state.Covector.x, 0.0f);
    }
#line 455 "wave_polarization.lusl"
    float x = dot(projectedWorld, state.AxisWorld);
    float y = dot(projectedWorld, cross(state.PropagationWorld, state.AxisWorld));
    float4 stokes = float4(1.0f, ((x * x) - (y * y)) / lengthSquared, ((2.0f * x) * y) / lengthSquared, 0.0f) * 0.5f;
    return max(dot(state.Covector, stokes), 0.0f);
}
#line 466 "wave_polarization.lusl"
float ComputeWavePlateRetardance(float3 propagationWorld, float3 normalWorld, float3 opticAxisWorld, float2 indices, float wavenumberThickness)
{
#line 472 "wave_polarization.lusl"
    float cosine = dot(propagationWorld, normalWorld);
    float3 forwardWorld = (cosine < 0.0f) ? (-normalWorld) : normalWorld;
    float3 tangentialWorld = propagationWorld - (forwardWorld * dot(propagationWorld, forwardWorld));
    float tangentialSquared = dot(tangentialWorld, tangentialWorld);
    float ordinaryPermittivity = indices.x * indices.x;
    float extraordinaryPermittivity = indices.y * indices.y;
    float anisotropy = extraordinaryPermittivity - ordinaryPermittivity;
    float axisNormal = dot(opticAxisWorld, forwardWorld);
    float axisTangential = dot(opticAxisWorld, tangentialWorld);
    float ordinary = sqrt(max(ordinaryPermittivity - tangentialSquared, 0.0f));
    float denominator = ordinaryPermittivity + ((anisotropy * axisNormal) * axisNormal);
    float discriminant = ordinaryPermittivity * (((extraordinaryPermittivity - tangentialSquared) * denominator) - ((anisotropy * axisTangential) * axisTangential));
#line 485 "wave_polarization.lusl"
    float extraordinary = (sqrt(max(discriminant, 0.0f)) - ((anisotropy * axisNormal) * axisTangential)) / denominator;
    return wavenumberThickness * (extraordinary - ordinary);
}
#line 495 "wave_polarization.lusl"
void ApplyWaveBirefringentPlate(inout WavePolarization inoutState, float3 normalWorld, float3 opticAxisWorld, float2 indices, float wavenumberThickness)
{
#line 501 "wave_polarization.lusl"
    float retardance = ComputeWavePlateRetardance(inoutState.PropagationWorld, normalWorld, opticAxisWorld, indices, wavenumberThickness);
#line 506 "wave_polarization.lusl"
    float3 ordinaryWorld = MakeWavePolarizationAxis(inoutState.PropagationWorld, cross(inoutState.PropagationWorld, opticAxisWorld));
#line 508 "wave_polarization.lusl"
    float3 axisYWorld = cross(inoutState.PropagationWorld, inoutState.AxisWorld);
    float4 covector = RotateWaveStokesToAxis(inoutState.Covector, float2(dot(ordinaryWorld, inoutState.AxisWorld), dot(ordinaryWorld, axisYWorld)));
#line 512 "wave_polarization.lusl"
    float cosine = cos(retardance);
    float sine = sin(retardance);
    inoutState.Covector = float4(covector.x, covector.y, (cosine * covector.z) - (sine * covector.w), (sine * covector.z) + (cosine * covector.w));
#line 518 "wave_polarization.lusl"
    inoutState.AxisWorld = ordinaryWorld;
}
#line 526 "wave_polarization.lusl"
float MeasureWaveEllipticalPolarizer(WavePolarization state, float3 axisWorld, float ellipticity)
{
    float3 projectedWorld = ProjectWavePolarizationAxis(state.PropagationWorld, axisWorld);
    float lengthSquared = dot(projectedWorld, projectedWorld);
    if (lengthSquared <= WAVE_POLARIZATION_PARALLEL_SINE_SQUARED)
    {
#line 531 "wave_polarization.lusl"
        return max(0.5f * (state.Covector.x + (sin(2.0f * ellipticity) * state.Covector.w)), 0.0f);
    }
#line 532 "wave_polarization.lusl"
    float2 axis = float2(dot(projectedWorld, state.AxisWorld), dot(projectedWorld, cross(state.PropagationWorld, state.AxisWorld))) / sqrt(lengthSquared);
#line 535 "wave_polarization.lusl"
    float4 covector = RotateWaveStokesToAxis(state.Covector, axis);
    return max(0.5f * dot(covector, MakeWaveEllipticalStokes(ellipticity)), 0.0f);
}
// clang-format on
