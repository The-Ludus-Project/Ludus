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
// The implementation is original; it uses neither paper's code.
namespace ludus::graphics::renderer::internal
{
namespace
{
constexpr float32 MAXIMUM_REFLECTANCE = 0.99f;
/// Squared sine below which two directions are parallel; see wave_polarization.slang.
constexpr float32 PARALLEL_SINE_SQUARED = 1e-10f;
/// Absolute direction component below which MakeWavePolarizationAxis may use the y axis as its helper.
constexpr float32 HELPER_COSINE = 0.9f;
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
    const math::Vector3 projectedWorld = axisWorld - directionWorld * math::Dot(axisWorld, directionWorld);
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
    const math::Vector2 sineOverEtaSquared =
        DivideComplex({1 - clampedCosine * clampedCosine, 0}, MultiplyComplex(eta, eta));
    const math::Vector2 transmittedCosine = ComputePrincipalSquareRoot(math::Vector2{1, 0} - sineOverEtaSquared);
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
    const float32 perpendicularReflectance = math::Dot(perpendicular, perpendicular);
    const float32 parallelReflectance = math::Dot(parallel, parallel);
    const math::Vector2 cross = MultiplyComplex(perpendicular, {parallel.X, -parallel.Y});
    if (isThin == false && isReflected == true)
    {
        return MakeReflectionMueller(perpendicular, parallel);
    }
    const float32 perpendicularTransmittance = math::Max(1 - perpendicularReflectance, 0.0f);
    const float32 parallelTransmittance = math::Max(1 - parallelReflectance, 0.0f);
    if (isThin == false)
    {
        return NormalizeMueller(0.5f * (parallelTransmittance + perpendicularTransmittance),
                                0.5f * (parallelTransmittance - perpendicularTransmittance),
                                math::Sqrt(perpendicularTransmittance * parallelTransmittance),
                                0);
    }
    const float32 series = 1 - perpendicularReflectance * parallelReflectance;
    const float32 crossTransmittance = series > 0 ? perpendicularTransmittance * parallelTransmittance / series : 0;
    if (isReflected == true)
    {
        const float32 perpendicularThin = 2 * perpendicularReflectance / (1 + perpendicularReflectance);
        const float32 parallelThin = 2 * parallelReflectance / (1 + parallelReflectance);
        return NormalizeMueller(0.5f * (parallelThin + perpendicularThin),
                                0.5f * (parallelThin - perpendicularThin),
                                cross.X * (1 + crossTransmittance),
                                cross.Y * (1 + crossTransmittance));
    }
    const float32 perpendicularThin = (1 - perpendicularReflectance) / (1 + perpendicularReflectance);
    const float32 parallelThin = (1 - parallelReflectance) / (1 + parallelReflectance);
    return NormalizeMueller(0.5f * (parallelThin + perpendicularThin),
                            0.5f * (parallelThin - perpendicularThin),
                            crossTransmittance,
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

WavePolarization
MakeWaveSensorPolarization(math::Vector3 propagationWorld, math::Vector3 analyzerAxisWorld, bool hasAnalyzer) noexcept
{
    WavePolarization result;
    result.PropagationWorld = propagationWorld;
    result.AxisWorld = MakeWavePolarizationAxis(propagationWorld, analyzerAxisWorld);
    result.Covector = hasAnalyzer == true ? math::Vector4{0.5f, 0.5f, 0, 0} : math::Vector4{1, 0, 0, 0};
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

float32 MeasureWaveUnpolarized(const WavePolarization& state) noexcept
{
    return math::Max(state.Covector.X, 0.0f);
}

float32 MeasureWaveLinearPolarizer(const WavePolarization& state, math::Vector3 axisWorld) noexcept
{
    const math::Vector3 projectedWorld =
        axisWorld - state.PropagationWorld * math::Dot(axisWorld, state.PropagationWorld);
    const float32 lengthSquared = math::Dot(projectedWorld, projectedWorld);
    if (lengthSquared <= PARALLEL_SINE_SQUARED)
    {
        return 0;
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
} // namespace ludus::graphics::renderer::internal
