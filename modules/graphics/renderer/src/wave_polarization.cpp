#include "internal/wave_polarization.h"

#include <ludus/foundation/math/scalar.hpp>

// Thanks to Shlomi Steinberg and Matt Pharr, "Wave Tracing: Generalizing The Path Integral To Wave Optics", Computer
// Graphics Forum 45(2), e70322 (2026), Section 3, https://doi.org/10.1111/cgf.70322 : wave tracing's beams carry
// Stokes parameters, so that the path integral it generalizes measures polarized light. And to Shlomi Steinberg,
// Pradeep Sen and Ling-Qi Yan, "Towards Practical Physical-Optics Rendering", ACM Transactions on Graphics 41(4),
// Article 132 (2022), https://doi.org/10.1145/3528223.3530119 : the s/p Stokes frames (x = p) and the Fresnel Mueller
// matrix of their Eq. (29), whose conventions the steinberg-physical-optics template follows and which are reused here.
//
// Departures, each declared in render-graph-authoring.md, "Polarimetric wave tracing":
// - The path carries the adjoint of its camera measurement, a Stokes covector, rather than the Stokes vector of its
//   light. A scattering event of Mueller matrix M maps the covector c to M^T c, and the measured intensity is c . S of
//   the emitted Stokes vector S. The scalar throughput keeps each event's unpolarized value, so the covector holds only
//   the event's normalized Mueller matrix, whose first element is one.
// - A rough event is the mixture of its single-scattering microfacet lobe, which has the Fresnel Mueller matrix of
//   the half vector, and an ideal depolarizer for its remaining (diffuse, multiple-scattering, layered) value.
// - Free-space operators (lattice, Fraunhofer, UTD and multiple-edge chains) are scalar on each Jones component, except
//   for the conducting edge model's UTD edges, whose connection Jones matrix ScatterWaveJonesPolarization applies.
// - Volume (medium and subsurface) events scatter through the phase matrix of a declared WavePhaseModel in the s/p
//   frames of their scattering plane. Thanks to James E. Hansen and Larry D. Travis, "Light Scattering in Planetary
//   Atmospheres", Space Science Reviews 16, 527-610 (1974), Section 2, https://doi.org/10.1007/BF00168069 , for the
//   single-scattering phase matrix and the degree of polarization of Rayleigh scattering by small spheres, reduced
//   here to the normalized form of the interface matrices: the tests derive it independently from the radiation of
//   the induced dipole.
// - Elliptical polarizers and analyzers (issue #2957) are ideal: the analyzer is a quarter-wave retarder followed by a
//   linear polarizer, and S3 > 0 is right-handed in the optics convention declared in wave_polarization.slang.
// - Glass transmittances come from the Fresnel denominators rather than 1 - R, and a polarizer or analyzer whose axis
//   lies along the propagation measures the average over its orientations; render-graph-authoring.md, "Frame and
//   grazing singularities", records the sweep behind both (issue #2954).
// The implementation is original; it uses neither paper's code.
//
// Thanks to Shlomi Steinberg, "Analytic Spectral Integration of Birefringence-Induced Iridescence", Computer Graphics
// Forum 38(4) (EGSR 2019), Section 3, Eq. (2), and Section 4, Eq. (24),
// https://ssteinberg.xyz/analytic_spectral_integration_of_birefringence_induced_iridescence.pdf : the normal modes of
// the ordinary and extraordinary waves in a uniaxial plate, whose order-0 paths interfere with the phase difference of
// their normal components (the paper's H_0, its most significant interference term). ApplyWaveBirefringentPlate keeps
// only those order-0 paths and unit face transmission, as an ideal retarder; render-graph-authoring.md, "Birefringent
// plate", declares the omitted internal reflections and Fresnel coefficients. It does not use the paper's code.
namespace ludus::graphics::renderer::internal
{
namespace
{
constexpr float32 MAXIMUM_REFLECTANCE = 0.99f;
/// Squared sine below which two directions are parallel; see wave_polarization.slang.
constexpr float32 PARALLEL_SINE_SQUARED = 1e-10f;
/// Absolute direction component below which MakeWavePolarizationAxis may use the y axis as its helper.
constexpr float32 HELPER_COSINE = 0.9f;
/// 1 / pi in binary32, as math.slang's INV_PI, so that the phase constants round as in wave_polarization.slang.
constexpr float32 INVERSE_PI = static_cast<float32>(1 / math::kPi);
/// The isotropic phase function, 1 / (4 pi) per steradian; WAVE_ISOTROPIC_PHASE in wave_polarization.slang.
constexpr float32 ISOTROPIC_PHASE = 0.25f * INVERSE_PI;
/// 3 / (16 pi) per steradian, which normalizes Rayleigh's (1 + cos^2) over the sphere; WAVE_RAYLEIGH_PHASE_SCALE.
constexpr float32 RAYLEIGH_PHASE_SCALE = 0.1875f * INVERSE_PI;
/// The largest ellipticity angle, a quarter of pi radians: circular polarization.
constexpr float32 MAXIMUM_ELLIPTICITY = math::kPiF / 4; // ludus-style: magic-number a quarter of pi
/// The power transmittance T = TRANSMITTANCE_SCALE cos_i Re(...) / |...|^2 of a Fresnel interface; see
/// ComputeReducedTransmittances.
constexpr float32 TRANSMITTANCE_SCALE = 4;
math::Vector2 MultiplyComplex(math::Vector2 first, math::Vector2 second) noexcept
{
    return {first.X * second.X - first.Y * second.Y, first.X * second.Y + first.Y * second.X};
}
/// numerator / denominator, or zero for a zero denominator: a zero relative index has no transmitted wave.
math::Vector2 DivideComplex(math::Vector2 numerator, math::Vector2 denominator) noexcept
{
    const float32 squaredMagnitude = math::Dot(denominator, denominator);
    if (squaredMagnitude <= 0)
    {
        return {0, 0};
    }
    return MultiplyComplex(numerator, {denominator.X, -denominator.Y}) / squaredMagnitude;
}
math::Vector2 ComputePrincipalSquareRoot(math::Vector2 value) noexcept
{
    const float32 magnitude = math::Sqrt(math::Dot(value, value));
    if (magnitude == 0)
    {
        return {0, 0};
    }
    if (value.X >= 0)
    {
        const float32 real = math::Sqrt((magnitude + value.X) * 0.5f);
        return {real, value.Y / (2 * real)};
    }
    float32 imaginary = math::Sqrt((magnitude - value.X) * 0.5f);
    imaginary = value.Y < 0 ? -imaginary : imaginary;
    return {value.Y / (2 * imaginary), imaginary};
}
math::Vector3 NormalizeVector(math::Vector3 value) noexcept
{
    return value / math::Sqrt(math::Dot(value, value));
}
/// axisWorld without its component along directionWorld.
math::Vector3 ProjectAxisAcross(math::Vector3 directionWorld, math::Vector3 axisWorld) noexcept
{
    return axisWorld - directionWorld * math::Dot(axisWorld, directionWorld);
}
/// cos_t, the principal square root of 1 - sin_i^2 / eta^2, whose real part is nonnegative.
math::Vector2 ComputeTransmittedCosine(float32 clampedCosine, math::Vector2 eta) noexcept
{
    const math::Vector2 sineOverEtaSquared =
        DivideComplex({1 - clampedCosine * clampedCosine, 0}, MultiplyComplex(eta, eta));
    return ComputePrincipalSquareRoot(math::Vector2{1, 0} - sineOverEtaSquared);
}
/// The power transmittances (X = T_s, Y = T_p) divided by TRANSMITTANCE_SCALE cos_i: 1 - |r|^2 =
/// 4 Re(u conj(v)) / |u + v|^2 for r = (u - v) / (u + v), so T_s = 4 cos_i Re(eta cos_t) / |cos_i + eta cos_t|^2 and
/// T_p = 4 cos_i Re(eta conj(cos_t)) / |eta cos_i + cos_t|^2. Unlike 1 - R, this does not cancel towards grazing
/// incidence, and the removed factor cos_i keeps the ratio T_p / T_s finite at grazing incidence itself. Zero for no
/// transmitted wave (total internal reflection or a zero index).
math::Vector2 ComputeReducedTransmittances(float32 clampedCosine, math::Vector2 eta) noexcept
{
    const math::Vector2 transmittedCosine = ComputeTransmittedCosine(clampedCosine, eta);
    const math::Vector2 etaTransmittedCosine = MultiplyComplex(eta, transmittedCosine);
    const math::Vector2 perpendicularSum{clampedCosine + etaTransmittedCosine.X, etaTransmittedCosine.Y};
    const math::Vector2 parallelSum = eta * clampedCosine + transmittedCosine;
    const float32 perpendicularDenominator = math::Dot(perpendicularSum, perpendicularSum);
    const float32 parallelDenominator = math::Dot(parallelSum, parallelSum);
    const float32 perpendicular = perpendicularDenominator > 0 ? etaTransmittedCosine.X / perpendicularDenominator : 0;
    const float32 parallel = parallelDenominator > 0 ? math::Dot(eta, transmittedCosine) / parallelDenominator : 0;
    return {math::Max(perpendicular, 0.0f), math::Max(parallel, 0.0f)};
}
math::Vector4 NormalizeMueller(float32 a, float32 b, float32 c, float32 d) noexcept
{
    if ((a > 0) == false || math::IsFinite(a) == false)
    {
        return {1, 0, 1, 0};
    }
    return {1, b / a, c / a, d / a};
}
math::Vector4 MakeReflectionMueller(math::Vector2 perpendicular, math::Vector2 parallel) noexcept
{
    const float32 perpendicularSquared = math::Dot(perpendicular, perpendicular);
    const float32 parallelSquared = math::Dot(parallel, parallel);
    const math::Vector2 cross = MultiplyComplex(perpendicular, {parallel.X, -parallel.Y});
    return NormalizeMueller(0.5f * (parallelSquared + perpendicularSquared),
                            0.5f * (parallelSquared - perpendicularSquared),
                            cross.X,
                            cross.Y);
}
math::Vector2 ConjugateComplex(math::Vector2 value) noexcept
{
    return {value.X, -value.Y};
}
} // namespace

math::Vector3 MakeWavePolarizationAxis(math::Vector3 directionWorld, math::Vector3 axisWorld) noexcept
{
    const math::Vector3 projectedWorld = ProjectAxisAcross(directionWorld, axisWorld);
    const float32 lengthSquared = math::Dot(projectedWorld, projectedWorld);
    if (lengthSquared > PARALLEL_SINE_SQUARED)
    {
        return projectedWorld / math::Sqrt(lengthSquared);
    }
    const math::Vector3 helperWorld =
        math::Abs(directionWorld.Y) < HELPER_COSINE ? math::Vector3{0, 1, 0} : math::Vector3{1, 0, 0};
    return NormalizeVector(math::Cross(helperWorld, directionWorld));
}

math::Vector4 RotateWaveStokesToAxis(math::Vector4 stokes, math::Vector2 axis) noexcept
{
    const float32 cosine = axis.X * axis.X - axis.Y * axis.Y;
    const float32 sine = 2 * axis.X * axis.Y;
    return {stokes.X, cosine * stokes.Y + sine * stokes.Z, -sine * stokes.Y + cosine * stokes.Z, stokes.W};
}

void ComputeWaveFresnelCoefficients(
    float32 cosine,
    math::Vector2 eta,
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): r_s then r_p, as in Fresnel.
    math::Vector2& outPerpendicular,
    math::Vector2& outParallel) noexcept
{
    const float32 clampedCosine = math::Clamp(cosine, 0.0f, 1.0f);
    const math::Vector2 incidentCosine{clampedCosine, 0};
    const math::Vector2 transmittedCosine = ComputeTransmittedCosine(clampedCosine, eta);
    const math::Vector2 etaTransmittedCosine = MultiplyComplex(eta, transmittedCosine);
    const math::Vector2 etaIncidentCosine = MultiplyComplex(eta, incidentCosine);
    outPerpendicular = DivideComplex(incidentCosine - etaTransmittedCosine, incidentCosine + etaTransmittedCosine);
    outParallel = DivideComplex(etaIncidentCosine - transmittedCosine, etaIncidentCosine + transmittedCosine);
}

math::Vector4 MakeWaveConductorMueller(float32 cosine, math::Vector2 eta) noexcept
{
    math::Vector2 perpendicular;
    math::Vector2 parallel;
    ComputeWaveFresnelCoefficients(cosine, eta, perpendicular, parallel);
    return MakeReflectionMueller(perpendicular, parallel);
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters): the cosine then the index, as in the Slang twin.
math::Vector4
MakeWaveDielectricMueller(float32 cosine, float32 eta, bool isThin, bool isViewerInside, bool isReflected) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const float32 relativeEta = isThin == false && isViewerInside == true ? 1 / eta : eta;
    math::Vector2 perpendicular;
    math::Vector2 parallel;
    ComputeWaveFresnelCoefficients(cosine, {relativeEta, 0}, perpendicular, parallel);
    if (isThin == false && isReflected == true)
    {
        return MakeReflectionMueller(perpendicular, parallel);
    }
    // Every transmitted term below carries the factor TRANSMITTANCE_SCALE cos_i of the transmittances, which the
    // normalization removes; the reduced transmittances keep the matrix's limit at grazing incidence.
    const float32 clampedCosine = math::Clamp(cosine, 0.0f, 1.0f);
    const math::Vector2 reduced = ComputeReducedTransmittances(clampedCosine, {relativeEta, 0});
    if (isThin == false)
    {
        return NormalizeMueller(0.5f * (reduced.Y + reduced.X),
                                0.5f * (reduced.Y - reduced.X),
                                math::Sqrt(reduced.X * reduced.Y),
                                0);
    }
    const float32 perpendicularTransmittance = TRANSMITTANCE_SCALE * clampedCosine * reduced.X;
    const float32 parallelTransmittance = TRANSMITTANCE_SCALE * clampedCosine * reduced.Y;
    // 1 - R_s R_p, and T_s T_p / (1 - R_s R_p), both divided by TRANSMITTANCE_SCALE cos_i.
    const float32 reducedSeries = reduced.X + reduced.Y - perpendicularTransmittance * reduced.Y;
    const float32 reducedCrossTransmittance = reducedSeries > 0 ? reduced.X * reduced.Y / reducedSeries : 0;
    if (isReflected == true)
    {
        const float32 perpendicularReflectance = math::Dot(perpendicular, perpendicular);
        const float32 parallelReflectance = math::Dot(parallel, parallel);
        const math::Vector2 cross = MultiplyComplex(perpendicular, {parallel.X, -parallel.Y});
        const float32 crossTransmittance = TRANSMITTANCE_SCALE * clampedCosine * reducedCrossTransmittance;
        const float32 perpendicularThin = 2 * perpendicularReflectance / (1 + perpendicularReflectance);
        const float32 parallelThin = 2 * parallelReflectance / (1 + parallelReflectance);
        return NormalizeMueller(0.5f * (parallelThin + perpendicularThin),
                                0.5f * (parallelThin - perpendicularThin),
                                cross.X * (1 + crossTransmittance),
                                cross.Y * (1 + crossTransmittance));
    }
    // T / (1 + R) = T / (2 - T), divided by TRANSMITTANCE_SCALE cos_i.
    const float32 perpendicularThin = reduced.X / (2 - perpendicularTransmittance);
    const float32 parallelThin = reduced.Y / (2 - parallelTransmittance);
    return NormalizeMueller(0.5f * (parallelThin + perpendicularThin),
                            0.5f * (parallelThin - perpendicularThin),
                            reducedCrossTransmittance,
                            0);
}

// Thanks to Ole Gulbrandsen, "Artist Friendly Metallic Fresnel", Journal of Computer Graphics Techniques 3(4), 2014,
// https://jcgt.org/published/0003/04/03/ : the complex index of normal reflectance r and edge tint g, here g = r.
math::Vector2 ConvertWaveReflectanceToIndex(float32 reflectance) noexcept
{
    const float32 r = math::Clamp(reflectance, 0.0f, MAXIMUM_REFLECTANCE);
    const float32 rootReflectance = math::Sqrt(r);
    const float32 minimumIndex = (1 - r) / (1 + r);
    const float32 maximumIndex = (1 + rootReflectance) / (1 - rootReflectance);
    const float32 n = r * minimumIndex + (1 - r) * maximumIndex;
    const float32 extinctionSquared = ((n + 1) * (n + 1) * r - (n - 1) * (n - 1)) / (1 - r);
    return {n, math::Sqrt(math::Max(extinctionSquared, 0.0f))};
}

bool IsWaveEllipticityValid(float32 ellipticity) noexcept
{
    return math::IsFinite(ellipticity) == true && math::Abs(ellipticity) <= MAXIMUM_ELLIPTICITY;
}

math::Vector4 MakeWaveEllipticalStokes(float32 ellipticity) noexcept
{
    return {1, math::Cos(2 * ellipticity), 0, math::Sin(2 * ellipticity)};
}

math::Vector4 ApplyWaveQuarterWaveRetarder(math::Vector4 stokes) noexcept
{
    return {stokes.X, stokes.Y, stokes.W, -stokes.Z};
}

math::Vector4 ApplyWaveQuarterWaveRetarderToCovector(math::Vector4 covector) noexcept
{
    return {covector.X, covector.Y, -covector.W, covector.Z};
}

WavePolarization MakeWaveEllipticalSensorPolarization(math::Vector3 propagationWorld,
                                                      math::Vector3 analyzerAxisWorld,
                                                      float32 ellipticity) noexcept
{
    WavePolarization result;
    result.PropagationWorld = propagationWorld;
    result.AxisWorld = MakeWavePolarizationAxis(propagationWorld, analyzerAxisWorld);
    const math::Vector3 projectedWorld = ProjectAxisAcross(propagationWorld, analyzerAxisWorld);
    if (math::Dot(projectedWorld, projectedWorld) <= PARALLEL_SINE_SQUARED)
    {
        // The analyzer averaged over its orientations keeps only its circular part.
        result.Covector = math::Vector4{1, 0, 0, math::Sin(2 * ellipticity)} * 0.5f;
        return result;
    }
    const math::Vector4 linearAnalyzer =
        math::Vector4{1, math::Cos(2 * ellipticity), math::Sin(2 * ellipticity), 0} * 0.5f;
    result.Covector = ApplyWaveQuarterWaveRetarderToCovector(linearAnalyzer);
    return result;
}

WavePolarization
MakeWaveSensorPolarization(math::Vector3 propagationWorld, math::Vector3 analyzerAxisWorld, bool hasAnalyzer) noexcept
{
    WavePolarization result;
    result.PropagationWorld = propagationWorld;
    result.AxisWorld = MakeWavePolarizationAxis(propagationWorld, analyzerAxisWorld);
    const math::Vector3 projectedWorld = ProjectAxisAcross(propagationWorld, analyzerAxisWorld);
    if (hasAnalyzer == false)
    {
        result.Covector = {1, 0, 0, 0};
    }
    else if (math::Dot(projectedWorld, projectedWorld) > PARALLEL_SINE_SQUARED)
    {
        result.Covector = {0.5f, 0.5f, 0, 0};
    }
    else
    {
        // An axis along the propagation has no transverse orientation: the analyzer averaged over its orientations.
        result.Covector = {0.5f, 0, 0, 0};
    }
    return result;
}

void ScatterWavePolarization(WavePolarization& inoutState,
                             math::Vector3 incidentWorld,
                             math::Vector3 normalWorld,
                             math::Vector4 mueller,
                             float32 polarizingWeight) noexcept
{
    const math::Vector3 axisYWorld = math::Cross(inoutState.PropagationWorld, inoutState.AxisWorld);
    math::Vector3 perpendicularWorld = math::Cross(incidentWorld, normalWorld);
    if (math::Dot(perpendicularWorld, perpendicularWorld) <= PARALLEL_SINE_SQUARED)
    {
        perpendicularWorld = math::Cross(incidentWorld, inoutState.PropagationWorld);
    }
    if (math::Dot(perpendicularWorld, perpendicularWorld) <= PARALLEL_SINE_SQUARED)
    {
        perpendicularWorld = axisYWorld;
    }
    perpendicularWorld = NormalizeVector(perpendicularWorld);
    const math::Vector3 parallelOutWorld = math::Cross(perpendicularWorld, inoutState.PropagationWorld);
    const math::Vector4 covector = RotateWaveStokesToAxis(
        inoutState.Covector,
        {math::Dot(parallelOutWorld, inoutState.AxisWorld), math::Dot(parallelOutWorld, axisYWorld)});
    const float32 weight = math::Clamp(polarizingWeight, 0.0f, 1.0f);
    const float32 depolarized = covector.X * (1 - weight);
    inoutState.Covector = {(covector.X + mueller.Y * covector.Y) * weight + depolarized,
                           (mueller.Y * covector.X + covector.Y) * weight,
                           (mueller.Z * covector.Z - mueller.W * covector.W) * weight,
                           (mueller.W * covector.Z + mueller.Z * covector.W) * weight};
    inoutState.AxisWorld = NormalizeVector(math::Cross(perpendicularWorld, incidentWorld));
    inoutState.PropagationWorld = incidentWorld;
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters): the direction, normal and axis mirror the Slang signature.
float32 ComputeWavePlateRetardance(math::Vector3 propagationWorld,
                                   math::Vector3 normalWorld,
                                   math::Vector3 opticAxisWorld,
                                   math::Vector2 indices,
                                   float32 wavenumberThickness) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const float32 cosine = math::Dot(propagationWorld, normalWorld);
    const math::Vector3 forwardWorld = cosine < 0 ? -normalWorld : normalWorld;
    const math::Vector3 tangentialWorld = propagationWorld - forwardWorld * math::Dot(propagationWorld, forwardWorld);
    const float32 tangentialSquared = math::Dot(tangentialWorld, tangentialWorld);
    const float32 ordinaryPermittivity = indices.X * indices.X;
    const float32 extraordinaryPermittivity = indices.Y * indices.Y;
    const float32 anisotropy = extraordinaryPermittivity - ordinaryPermittivity;
    const float32 axisNormal = math::Dot(opticAxisWorld, forwardWorld);
    const float32 axisTangential = math::Dot(opticAxisWorld, tangentialWorld);
    const float32 ordinary = math::Sqrt(math::Max(ordinaryPermittivity - tangentialSquared, 0.0f));
    const float32 denominator = ordinaryPermittivity + anisotropy * axisNormal * axisNormal;
    const float32 discriminant = ordinaryPermittivity * ((extraordinaryPermittivity - tangentialSquared) * denominator -
                                                         anisotropy * axisTangential * axisTangential);
    const float32 extraordinary =
        (math::Sqrt(math::Max(discriminant, 0.0f)) - anisotropy * axisNormal * axisTangential) / denominator;
    return wavenumberThickness * (extraordinary - ordinary);
}

void ApplyWaveBirefringentPlate(WavePolarization& inoutState,
                                math::Vector3 normalWorld,
                                math::Vector3 opticAxisWorld,
                                math::Vector2 indices,
                                float32 wavenumberThickness) noexcept
{
    const float32 retardance = ComputeWavePlateRetardance(inoutState.PropagationWorld,
                                                          normalWorld,
                                                          opticAxisWorld,
                                                          indices,
                                                          wavenumberThickness);
    const math::Vector3 ordinaryWorld =
        MakeWavePolarizationAxis(inoutState.PropagationWorld, math::Cross(inoutState.PropagationWorld, opticAxisWorld));
    const math::Vector3 axisYWorld = math::Cross(inoutState.PropagationWorld, inoutState.AxisWorld);
    const math::Vector4 covector =
        RotateWaveStokesToAxis(inoutState.Covector,
                               {math::Dot(ordinaryWorld, inoutState.AxisWorld), math::Dot(ordinaryWorld, axisYWorld)});
    const float32 cosineRetardance = math::Cos(retardance);
    const float32 sineRetardance = math::Sin(retardance);
    inoutState.Covector = {covector.X,
                           covector.Y,
                           cosineRetardance * covector.Z - sineRetardance * covector.W,
                           sineRetardance * covector.Z + cosineRetardance * covector.W};
    inoutState.AxisWorld = ordinaryWorld;
}

float32 EvaluateWavePhase(WavePhaseModel model, float32 cosine) noexcept
{
    if (model == WavePhaseModel::Rayleigh)
    {
        return RAYLEIGH_PHASE_SCALE * (1 + cosine * cosine);
    }
    return ISOTROPIC_PHASE;
}

math::Vector4 MakeWavePhaseMueller(WavePhaseModel model, float32 cosine) noexcept
{
    if (model != WavePhaseModel::Rayleigh)
    {
        return {1, 0, 1, 0};
    }
    const float32 cosineSquared = cosine * cosine;
    return NormalizeMueller(1 + cosineSquared, cosineSquared - 1, 2 * cosine, 0);
}

void ScatterWavePhasePolarization(WavePolarization& inoutState,
                                  math::Vector3 incidentWorld,
                                  WavePhaseModel model) noexcept
{
    const float32 cosine = math::Clamp(math::Dot(incidentWorld, inoutState.PropagationWorld), -1.0f, 1.0f);
    const float32 polarizingWeight = model == WavePhaseModel::Rayleigh ? 1.0f : 0.0f;
    ScatterWavePolarization(inoutState,
                            incidentWorld,
                            inoutState.PropagationWorld,
                            MakeWavePhaseMueller(model, cosine),
                            polarizingWeight);
}

float32 MeasureWaveUnpolarized(const WavePolarization& state) noexcept
{
    return math::Max(state.Covector.X, 0.0f);
}

float32 MeasureWaveLinearPolarizer(const WavePolarization& state, math::Vector3 axisWorld) noexcept
{
    const math::Vector3 projectedWorld = ProjectAxisAcross(state.PropagationWorld, axisWorld);
    const float32 lengthSquared = math::Dot(projectedWorld, projectedWorld);
    if (lengthSquared <= PARALLEL_SINE_SQUARED)
    {
        // An axis along the propagation has no transverse orientation: the polarizer averaged over its orientations,
        // which is the limit wherever one exists (for every measurement without a linear part).
        return math::Max(0.5f * state.Covector.X, 0.0f);
    }
    const float32 x = math::Dot(projectedWorld, state.AxisWorld);
    const float32 y = math::Dot(projectedWorld, math::Cross(state.PropagationWorld, state.AxisWorld));
    const math::Vector4 stokes{0.5f, 0.5f * (x * x - y * y) / lengthSquared, x * y / lengthSquared, 0};
    return math::Max(math::Dot(state.Covector, stokes), 0.0f);
}

float32 ScatterWaveJonesPolarization(WavePolarization& inoutState,
                                     const WaveJonesMatrix& jones,
                                     math::Vector3 axisXWorld) noexcept
{
    const float32 power = math::Dot(jones.Isotropic, jones.Isotropic) + math::Dot(jones.Linear, jones.Linear) +
                          math::Dot(jones.Diagonal, jones.Diagonal) + math::Dot(jones.Rotation, jones.Rotation);
    if ((power > 0) == false || math::IsFinite(power) == false)
    {
        return 0;
    }
    // Express the covector in the matrix's frame, then map it to J^H Gamma J with Gamma = [[c0 + c1, c2 + i c3],
    // [c2 - i c3, c0 - c1]], so that the measurement tr(Gamma rho) of a coherency matrix rho = E E^H is c . S. The
    // operators' exp(-i k r) fields are the conjugates of the exp(+i k r) fields that the Stokes convention assumes.
    const math::Vector3 axisWorld = MakeWavePolarizationAxis(inoutState.PropagationWorld, axisXWorld);
    const math::Vector3 stateYWorld = math::Cross(inoutState.PropagationWorld, inoutState.AxisWorld);
    const math::Vector4 covector =
        RotateWaveStokesToAxis(inoutState.Covector,
                               {math::Dot(axisWorld, inoutState.AxisWorld), math::Dot(axisWorld, stateYWorld)});
    const math::Vector2 first = ConjugateComplex(jones.Isotropic + jones.Linear);
    const math::Vector2 upper = ConjugateComplex(jones.Diagonal + jones.Rotation);
    const math::Vector2 lower = ConjugateComplex(jones.Diagonal - jones.Rotation);
    const math::Vector2 last = ConjugateComplex(jones.Isotropic - jones.Linear);
    const float32 topLeft = covector.X + covector.Y;
    const float32 bottomRight = covector.X - covector.Y;
    const math::Vector2 offDiagonal{covector.Z, covector.W};
    // Gamma J: rows (topLeft, offDiagonal) and (conj(offDiagonal), bottomRight) times the columns (first, lower) and
    // (upper, last).
    const math::Vector2 productTopLeft = first * topLeft + MultiplyComplex(offDiagonal, lower);
    const math::Vector2 productTopRight = upper * topLeft + MultiplyComplex(offDiagonal, last);
    const math::Vector2 productBottomLeft = MultiplyComplex(ConjugateComplex(offDiagonal), first) + lower * bottomRight;
    const math::Vector2 productBottomRight = MultiplyComplex(ConjugateComplex(offDiagonal), upper) + last * bottomRight;
    // J^H (Gamma J): the first row of J^H is (conj(first), conj(lower)), the second (conj(upper), conj(last)).
    const float32 resultTopLeft = (MultiplyComplex(ConjugateComplex(first), productTopLeft) +
                                   MultiplyComplex(ConjugateComplex(lower), productBottomLeft))
                                      .X;
    const math::Vector2 resultTopRight = MultiplyComplex(ConjugateComplex(first), productTopRight) +
                                         MultiplyComplex(ConjugateComplex(lower), productBottomRight);
    const float32 resultBottomRight = (MultiplyComplex(ConjugateComplex(upper), productTopRight) +
                                       MultiplyComplex(ConjugateComplex(last), productBottomRight))
                                          .X;
    const float32 inversePower = 1 / power;
    inoutState.Covector = math::Vector4{0.5f * (resultTopLeft + resultBottomRight),
                                        0.5f * (resultTopLeft - resultBottomRight),
                                        resultTopRight.X,
                                        resultTopRight.Y} *
                          inversePower;
    inoutState.AxisWorld = axisWorld;
    return power;
}

float32
MeasureWaveEllipticalPolarizer(const WavePolarization& state, math::Vector3 axisWorld, float32 ellipticity) noexcept
{
    const math::Vector3 projectedWorld = ProjectAxisAcross(state.PropagationWorld, axisWorld);
    const float32 lengthSquared = math::Dot(projectedWorld, projectedWorld);
    if (lengthSquared <= PARALLEL_SINE_SQUARED)
    {
        // The polarizer averaged over its orientations keeps only its circular part.
        return math::Max(0.5f * (state.Covector.X + math::Sin(2 * ellipticity) * state.Covector.W), 0.0f);
    }
    const math::Vector2 axis =
        math::Vector2{math::Dot(projectedWorld, state.AxisWorld),
                      math::Dot(projectedWorld, math::Cross(state.PropagationWorld, state.AxisWorld))} /
        math::Sqrt(lengthSquared);
    const math::Vector4 covector = RotateWaveStokesToAxis(state.Covector, axis);
    return math::Max(0.5f * math::Dot(covector, MakeWaveEllipticalStokes(ellipticity)), 0.0f);
}
} // namespace ludus::graphics::renderer::internal
