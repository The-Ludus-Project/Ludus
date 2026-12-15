#include "internal/reference_coating.h"
#include "../shaders/coated_diffuse_layout.h"
#include "internal/reference_conductor.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/status.hpp>

// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, Physically Based Rendering,
// 4th edition (2023), sections 9.7 and 14.3, for rough dielectric transmission and
// layered BSDF random walks:
// https://pbr-book.org/4ed/Light_Transport_II_Volume_Rendering/Scattering_from_Layered_Materials. Adapted from pbrt-v4
// revision b0bdf461ba5dd6504b70ebf0932acc0fe7aa744f, src/pbrt/bxdfs.{h,cpp} and util/scattering.h, Copyright 1998-2020
// the authors, licensed under Apache-2.0 (see third_party/pbrt/LICENSE.txt). Specialization: isotropic rough dielectric
// over opaque Lambertian, zero medium scattering, RGB throughput, ten internal events. Philox addresses replace PCG;
// path ratios are accumulated directly to avoid products of conditional densities.
// Thanks to Michał Drobot, "Practical Multilayered Materials in Call of Duty: Infinite Warfare",
// SIGGRAPH 2017 Physically Based Shading course, slide 51, for skipping diffuse work on black albedo.
// https://research.activision.com/publications/archives/practical-multilayered-materials-in-call-of-dutyinfinite-warfare
// Here the runtime shortcut retains the interface proposal and its null transmission events.
// Thanks to Drobot, slides 39 and 45-48 of the same deck, for metallic paint as one coat over a conductor. The
// conductor substrate is pbrt-v4's CoatedConductorBxDF (LayeredBxDF<DielectricBxDF, ConductorBxDF, true>) with zero
// medium albedo: its complex index is divided by the coat index inside the layer, as CoatedConductorMaterial does,
// and it reuses this file's GGX terms with the reference conductor's Fresnel. See "Coated conductor layer" in
// docs/architecture/renderer-systems.md.
// Departure from pbrt-v4 for both substrates: LayeredBxDF::f weights its exit connection after a substrate
// proposal by exitInterface.PDF(-w, wi), the density of the outside direction, while its partner connection
// through the presampled exit proposal is weighted by densities of the internal direction. The two weights then
// need not sum to one, which biased the value and broke its reciprocity (3% for a coated diffuse and 8% for a
// coated conductor at grazing light). Here both use the internal direction's densities.
namespace ludus::graphics::renderer::internal
{
using namespace foundation;
namespace math = foundation::math;
using content::scene_format::LUDUS_COATING_MAX_DEPTH;
using content::scene_format::LUDUS_COATING_MIN_ALPHA;
namespace
{
math::Vector3 NormalizeCoatingVector(math::Vector3 value) noexcept
{
    math::Vector3 result{};
    static_cast<void>(math::TryNormalize(value, result));
    return result;
}
struct CoatingFrame final
{
    math::Vector3 AxisXWorld;
    math::Vector3 AxisYWorld;
    math::Vector3 NormalWorld;
};
CoatingFrame MakeCoatingFrame(math::Vector3 normalWorld) noexcept
{
    const math::Vector3 axisXWorld = NormalizeCoatingVector(math::Cross(
        math::Abs(normalWorld.Z) < COATING_BASIS_SWITCH_COSINE ? math::Vector3{0, 0, 1} : math::Vector3{0, 1, 0},
        normalWorld));
    return {axisXWorld, math::Cross(normalWorld, axisXWorld), normalWorld};
}
math::Vector3 TransformCoatingToTangent(const CoatingFrame& frame, math::Vector3 directionWorld) noexcept
{
    return {math::Dot(directionWorld, frame.AxisXWorld),
            math::Dot(directionWorld, frame.AxisYWorld),
            math::Dot(directionWorld, frame.NormalWorld)};
}
math::Vector3 TransformCoatingToWorld(const CoatingFrame& frame, math::Vector3 directionTangent) noexcept
{
    return NormalizeCoatingVector(frame.AxisXWorld * directionTangent.X + frame.AxisYWorld * directionTangent.Y +
                                  frame.NormalWorld * directionTangent.Z);
}
class CoatingRandomStream final
{
public:
    LUDUS_INLINE CoatingRandomStream(ReferenceBsdfRandomContext random, uint32 domain) noexcept
        : mKey{random.Key.Value ^ (uint64{domain} << COATING_KEY_WORD_SHIFT)}, mAddress(random.Address)
    {
        mAddress.Dimension = static_cast<uint16>(uint32{mAddress.Dimension} * COATING_DIMENSIONS_PER_EVENT);
    }
    LUDUS_INLINE float32 NextFloat() noexcept
    {
        const float32 result = math::SampleFloat01(mKey, mAddress);
        ++mAddress.Dimension;
        return result;
    }
    LUDUS_INLINE math::Vector3 NextThree() noexcept
    {
        const float32 first = NextFloat();
        const float32 second = NextFloat();
        const float32 third = NextFloat();
        return {first, second, third};
    }

private:
    math::RandomKey mKey;
    math::RandomAddress mAddress;
};
float32 ComputeCoatingFresnel(float32 cosine, float32 eta) noexcept
{
    cosine = math::Clamp(cosine, -1.0F, 1.0F);
    if (cosine < 0)
    {
        eta = 1 / eta;
        cosine = -cosine;
    }
    const float32 transmittedSineSquared = (1 - cosine * cosine) / (eta * eta);
    if (transmittedSineSquared >= 1)
    {
        return 1;
    }
    const float32 transmittedCosine = math::Sqrt(1 - transmittedSineSquared);
    const float32 parallel = (eta * cosine - transmittedCosine) / (eta * cosine + transmittedCosine);
    const float32 perpendicular = (cosine - eta * transmittedCosine) / (cosine + eta * transmittedCosine);
    return (parallel * parallel + perpendicular * perpendicular) * 0.5F;
}
float32 ComputeCoatingDistribution(float32 alpha, math::Vector3 halfTangent) noexcept
{
    const float32 cosineSquared = halfTangent.Z * halfTangent.Z;
    if (cosineSquared * cosineSquared < COATING_MIN_NORMAL_COSINE_FOURTH)
    {
        return 0;
    }
    const float32 alphaSquared = alpha * alpha;
    const float32 denominator =
        halfTangent.X * halfTangent.X + halfTangent.Y * halfTangent.Y + alphaSquared * halfTangent.Z * halfTangent.Z;
    return alphaSquared / (math::kPiF * denominator * denominator);
}
float32 ComputeCoatingProjectedLength(float32 alpha, math::Vector3 directionTangent) noexcept
{
    return math::Sqrt(directionTangent.Z * directionTangent.Z +
                      alpha * alpha *
                          (directionTangent.X * directionTangent.X + directionTangent.Y * directionTangent.Y));
}
float32 ComputeCoatingGeometry(float32 alpha, math::Vector3 viewTangent, math::Vector3 lightTangent) noexcept
{
    const float32 viewCosine = math::Abs(viewTangent.Z);
    const float32 lightCosine = math::Abs(lightTangent.Z);
    return 2 * viewCosine * lightCosine /
           (ComputeCoatingProjectedLength(alpha, viewTangent) * lightCosine +
            ComputeCoatingProjectedLength(alpha, lightTangent) * viewCosine);
}
float32 ComputeCoatingNormalPdf(float32 alpha, math::Vector3 viewTangent, math::Vector3 halfTangent) noexcept
{
    return 2 * ComputeCoatingDistribution(alpha, halfTangent) * math::Abs(math::Dot(viewTangent, halfTangent)) /
           (math::Abs(viewTangent.Z) + ComputeCoatingProjectedLength(alpha, viewTangent));
}
math::Vector3 SampleCoatingNormal(float32 alpha, math::Vector3 viewTangent, math::Vector2 samples) noexcept
{
    math::Vector3 stretchedTangent =
        NormalizeCoatingVector({alpha * viewTangent.X, alpha * viewTangent.Y, viewTangent.Z});
    if (stretchedTangent.Z < 0)
    {
        stretchedTangent = -stretchedTangent;
    }
    const math::Vector3 firstTangent = stretchedTangent.Z < COATING_BASIS_SWITCH_COSINE
                                           ? NormalizeCoatingVector(math::Cross({0, 0, 1}, stretchedTangent))
                                           : math::Vector3{1, 0, 0};
    const math::Vector3 secondTangent = math::Cross(stretchedTangent, firstTangent);
    const float32 radius = math::Sqrt(samples.X);
    const float32 angle = math::kTauF * samples.Y;
    const float32 diskX = radius * math::Cos(angle);
    const float32 diskY = radius * math::Sin(angle);
    const float32 blend = (1 + stretchedTangent.Z) * 0.5F;
    const float32 warpedY = (1 - blend) * math::Sqrt(math::Max(0.0F, 1 - diskX * diskX)) + blend * diskY;
    const float32 projectedZ = math::Sqrt(math::Max(0.0F, 1 - diskX * diskX - warpedY * warpedY));
    const math::Vector3 projectedTangent =
        firstTangent * diskX + secondTangent * warpedY + stretchedTangent * projectedZ;
    return NormalizeCoatingVector(
        {alpha * projectedTangent.X, alpha * projectedTangent.Y, math::Max(COATING_MIN_NORMAL_Z, projectedTangent.Z)});
}
// Microfacet width, relative IOR and the three tangent-space directions have distinct optical roles.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
float32 ComputeCoatingInterfaceWithNormal(float32 alpha,
                                          float32 eta,
                                          math::Vector3 viewTangent,
                                          math::Vector3 lightTangent,
                                          math::Vector3 halfTangent,
                                          bool isRadiance,
                                          uint32 choices,
                                          float32& outPdf) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    outPdf = 0;
    if (viewTangent.Z == 0 || lightTangent.Z == 0)
    {
        return 0;
    }
    const bool isReflection = viewTangent.Z * lightTangent.Z > 0;
    const float32 relativeEta = isReflection == true ? 1 : (viewTangent.Z > 0 ? eta : 1 / eta);
    if (halfTangent.Z < 0)
    {
        halfTangent = -halfTangent;
    }
    const float32 viewDotHalf = math::Dot(viewTangent, halfTangent);
    const float32 lightDotHalf = math::Dot(lightTangent, halfTangent);
    if (viewDotHalf * viewTangent.Z < 0 || lightDotHalf * lightTangent.Z < 0 || halfTangent.Z == 0)
    {
        return 0;
    }
    const float32 reflectance = ComputeCoatingFresnel(viewDotHalf, eta);
    const float32 reflectionProbability = (choices & COATING_REFLECTION) != 0 ? reflectance : 0;
    const float32 transmissionProbability = (choices & COATING_TRANSMISSION) != 0 ? 1 - reflectance : 0;
    const float32 totalProbability = reflectionProbability + transmissionProbability;
    if (totalProbability == 0)
    {
        return 0;
    }
    const float32 distribution = ComputeCoatingDistribution(alpha, halfTangent);
    const float32 geometry = ComputeCoatingGeometry(alpha, viewTangent, lightTangent);
    const float32 normalPdf = ComputeCoatingNormalPdf(alpha, viewTangent, halfTangent);
    if (isReflection == true)
    {
        outPdf = normalPdf * reflectionProbability /
                 (COATING_REFLECTION_JACOBIAN * math::Abs(viewDotHalf) * totalProbability);
        return distribution * geometry * reflectance /
               math::Abs(COATING_REFLECTION_JACOBIAN * viewTangent.Z * lightTangent.Z);
    }
    const float32 halfSum = lightDotHalf + viewDotHalf / relativeEta;
    const float32 denominator = halfSum * halfSum;
    if (denominator == 0)
    {
        return 0;
    }
    outPdf = normalPdf * math::Abs(lightDotHalf) / denominator * transmissionProbability / totalProbability;
    const float32 value = (1 - reflectance) * distribution * geometry *
                          math::Abs(viewDotHalf * lightDotHalf / (viewTangent.Z * lightTangent.Z * denominator));
    return isRadiance == true ? value / (relativeEta * relativeEta) : value;
}
float32 ComputeCoatingInterface(float32 alpha,
                                float32 eta,
                                math::Vector3 viewTangent,
                                math::Vector3 lightTangent,
                                bool isRadiance,
                                uint32 choices,
                                float32& outPdf) noexcept
{
    const bool isReflection = viewTangent.Z * lightTangent.Z > 0;
    const float32 relativeEta = isReflection == true ? 1 : (viewTangent.Z > 0 ? eta : 1 / eta);
    const math::Vector3 halfTangent = NormalizeCoatingVector(viewTangent + lightTangent * relativeEta);
    return ComputeCoatingInterfaceWithNormal(alpha,
                                             eta,
                                             viewTangent,
                                             lightTangent,
                                             halfTangent,
                                             isRadiance,
                                             choices,
                                             outPdf);
}
struct CoatingInterfaceSample final
{
    math::Vector3 DirectionTangent{};
    float32 Value = 0;
    float32 Pdf = 0;
    bool IsTransmission = false;
    bool HasSample = false;
};
CoatingInterfaceSample SampleCoatingInterface(float32 alpha,
                                              float32 eta,
                                              math::Vector3 viewTangent,
                                              math::Vector3 samples,
                                              bool isRadiance,
                                              uint32 choices) noexcept
{
    CoatingInterfaceSample result;
    if (viewTangent.Z == 0)
    {
        return result;
    }
    math::Vector3 halfTangent = SampleCoatingNormal(alpha, viewTangent, {samples.Y, samples.Z});
    const math::Vector3 distributionNormalTangent = halfTangent;
    const float32 reflectance = ComputeCoatingFresnel(math::Dot(viewTangent, halfTangent), eta);
    const float32 reflectionProbability = (choices & COATING_REFLECTION) != 0 ? reflectance : 0;
    const float32 transmissionProbability = (choices & COATING_TRANSMISSION) != 0 ? 1 - reflectance : 0;
    if (reflectionProbability + transmissionProbability == 0)
    {
        return result;
    }
    const bool isReflection = samples.X < reflectionProbability / (reflectionProbability + transmissionProbability);
    if (isReflection == true)
    {
        result.DirectionTangent = halfTangent * (2 * math::Dot(viewTangent, halfTangent)) - viewTangent;
        if (result.DirectionTangent.Z * viewTangent.Z <= 0)
        {
            return result;
        }
    }
    else
    {
        float32 cosine = math::Dot(viewTangent, halfTangent);
        float32 relativeEta = eta;
        if (cosine < 0)
        {
            relativeEta = 1 / relativeEta;
            halfTangent = -halfTangent;
            cosine = -cosine;
        }
        const float32 sineSquared = math::Max(0.0F, 1 - cosine * cosine) / (relativeEta * relativeEta);
        if (sineSquared >= 1)
        {
            return result;
        }
        result.DirectionTangent =
            -viewTangent / relativeEta + halfTangent * (cosine / relativeEta - math::Sqrt(1 - sineSquared));
        if (result.DirectionTangent.Z * viewTangent.Z >= 0)
        {
            return result;
        }
        result.IsTransmission = true;
    }
    result.Value = ComputeCoatingInterfaceWithNormal(alpha,
                                                     eta,
                                                     viewTangent,
                                                     result.DirectionTangent,
                                                     distributionNormalTangent,
                                                     isRadiance,
                                                     choices,
                                                     result.Pdf);
    result.HasSample = result.Value > 0 && result.Pdf > 0 && result.DirectionTangent.Z != 0;
    return result;
}
math::Vector3 SampleCoatingBase(math::Vector3 samples) noexcept
{
    const float32 radius = math::Sqrt(samples.Y);
    const float32 angle = math::kTauF * samples.Z;
    return {radius * math::Cos(angle), radius * math::Sin(angle), math::Sqrt(math::Max(0.0F, 1 - samples.Y))};
}
float32 ComputeCoatingTransmittance(float32 thickness, math::Vector3 directionTangent) noexcept
{
    return directionTangent.Z != 0
               ? static_cast<float32>(math::Exp(static_cast<float64>(-math::Abs(thickness / directionTangent.Z))))
               : 0;
}
float32 ComputeCoatingPowerWeight(float32 first, float32 second) noexcept
{
    return first * first / (first * first + second * second);
}
float32 GetCoatingMaximum(math::Vector3 value) noexcept
{
    return math::Max(value.X, math::Max(value.Y, value.Z));
}
/// The coat and the opaque substrate beneath it, read once from the material.
struct CoatingLayer final
{
    float32 Alpha = 0;
    float32 Eta = 1;
    float32 Thickness = 0;
    bool IsConductor = false;
    math::Vector3 Albedo{};
    float32 ConductorAlpha = 0;
    math::Vector3 ConductorEta{1, 1, 1};
    math::Vector3 ConductorK{};
};
CoatingLayer MakeCoatingLayer(const ReferenceBsdf& bsdf) noexcept
{
    CoatingLayer layer;
    layer.Alpha = bsdf.Scattering.AlphaU;
    layer.Eta = bsdf.Scattering.CoatingEta;
    layer.Thickness = bsdf.Scattering.CoatingThickness;
    layer.IsConductor = bsdf.Scattering.Model == content::scene_format::MaterialModel::CoatedConductor;
    layer.Albedo = bsdf.BaseColor;
    if (layer.IsConductor == true)
    {
        // The conductor's index is relative to the coat it lies beneath.
        layer.ConductorAlpha = bsdf.Scattering.AlphaV;
        layer.ConductorEta =
            math::Vector3{bsdf.Scattering.Eta[0], bsdf.Scattering.Eta[1], bsdf.Scattering.Eta[2]} / layer.Eta;
        layer.ConductorK = math::Vector3{bsdf.Scattering.K[0], bsdf.Scattering.K[1], bsdf.Scattering.K[2]} / layer.Eta;
    }
    return layer;
}
/// A black diffuse substrate absorbs every transmitted path; a conductor always reflects.
bool HasCoatingSubstrate(const CoatingLayer& layer) noexcept
{
    return layer.IsConductor == true || GetCoatingMaximum(layer.Albedo) > 0;
}
/// Substrate reflection toward incidentTangent seen from outgoingTangent, both in the upper hemisphere:
/// f |cos(incident)| = Reflectance * Scale, and Pdf is the substrate sampler's density of incidentTangent.
struct CoatingSubstrateConnection final
{
    math::Vector3 Reflectance{};
    float32 Scale = 0;
    float32 Pdf = 0;
};
CoatingSubstrateConnection ConnectCoatingSubstrate(const CoatingLayer& layer,
                                                   math::Vector3 outgoingTangent,
                                                   math::Vector3 incidentTangent) noexcept
{
    if (layer.IsConductor == false)
    {
        const float32 pdf = math::Abs(incidentTangent.Z) / math::kPiF;
        return {layer.Albedo, pdf, pdf};
    }
    if (outgoingTangent.Z <= 0 || incidentTangent.Z <= 0)
    {
        return {};
    }
    const math::Vector3 halfTangent = NormalizeCoatingVector(outgoingTangent + incidentTangent);
    const float32 outgoingDotHalf = math::Dot(outgoingTangent, halfTangent);
    if (halfTangent.Z <= 0 || outgoingDotHalf <= 0)
    {
        return {};
    }
    const float32 alpha = layer.ConductorAlpha;
    const float32 distribution = ComputeCoatingDistribution(alpha, halfTangent);
    const float32 geometry = ComputeCoatingGeometry(alpha, outgoingTangent, incidentTangent);
    return {{ComputeReferenceConductorFresnel(outgoingDotHalf, layer.ConductorEta.X, layer.ConductorK.X),
             ComputeReferenceConductorFresnel(outgoingDotHalf, layer.ConductorEta.Y, layer.ConductorK.Y),
             ComputeReferenceConductorFresnel(outgoingDotHalf, layer.ConductorEta.Z, layer.ConductorK.Z)},
            distribution * geometry / (COATING_REFLECTION_JACOBIAN * outgoingTangent.Z),
            ComputeCoatingNormalPdf(alpha, outgoingTangent, halfTangent) /
                (COATING_REFLECTION_JACOBIAN * outgoingDotHalf)};
}
/// One substrate proposal: Weight is f |cos| / pdf, and Connection the matching evaluation.
struct CoatingSubstrateSample final
{
    math::Vector3 DirectionTangent{};
    math::Vector3 Weight{};
    float32 Pdf = 0;
    CoatingSubstrateConnection Connection{};
    bool HasSample = false;
};
CoatingSubstrateSample
SampleCoatingSubstrate(const CoatingLayer& layer, math::Vector3 outgoingTangent, math::Vector3 samples) noexcept
{
    CoatingSubstrateSample result;
    if (layer.IsConductor == false)
    {
        result.DirectionTangent = SampleCoatingBase(samples);
        result.Weight = layer.Albedo;
        result.Pdf = result.DirectionTangent.Z / math::kPiF;
        result.HasSample = true;
        return result;
    }
    if (outgoingTangent.Z <= 0)
    {
        return result;
    }
    const math::Vector3 normalTangent =
        SampleCoatingNormal(layer.ConductorAlpha, outgoingTangent, {samples.Y, samples.Z});
    const math::Vector3 directionTangent =
        normalTangent * (2 * math::Dot(outgoingTangent, normalTangent)) - outgoingTangent;
    if (directionTangent.Z <= 0)
    {
        return result; // A visible normal reflected below the substrate is a null proposal.
    }
    result.Connection = ConnectCoatingSubstrate(layer, outgoingTangent, directionTangent);
    if (result.Connection.Pdf <= 0)
    {
        return result;
    }
    result.DirectionTangent = directionTangent;
    result.Pdf = result.Connection.Pdf;
    result.Weight = result.Connection.Reflectance * (result.Connection.Scale / result.Pdf);
    result.HasSample = true;
    return result;
}
float32 EvaluateCoatingPdf(const CoatingLayer& layer,
                           math::Vector3 viewTangent,
                           math::Vector3 lightTangent,
                           ReferenceBsdfRandomContext random) noexcept
{
    const float32 alpha = layer.Alpha;
    const float32 eta = layer.Eta;
    float32 sum = 0;
    static_cast<void>(ComputeCoatingInterface(alpha, eta, viewTangent, lightTangent, true, COATING_REFLECTION, sum));
    if (HasCoatingSubstrate(layer) == true)
    {
        CoatingRandomStream stream(random, COATING_PDF_DOMAIN);
        const CoatingInterfaceSample entrance =
            SampleCoatingInterface(alpha, eta, viewTangent, stream.NextThree(), true, COATING_TRANSMISSION);
        const CoatingInterfaceSample exit =
            SampleCoatingInterface(alpha, eta, lightTangent, stream.NextThree(), false, COATING_TRANSMISSION);
        if (entrance.HasSample == true && exit.HasSample == true)
        {
            // pbrt-v4's MIS estimate of the transmit-reflect-transmit density: the substrate density toward the
            // exit proposal, and the exit density from a substrate proposal.
            const CoatingSubstrateSample base =
                SampleCoatingSubstrate(layer, -entrance.DirectionTangent, stream.NextThree());
            if (base.HasSample == true)
            {
                const float32 reversePdf =
                    ConnectCoatingSubstrate(layer, -entrance.DirectionTangent, -exit.DirectionTangent).Pdf;
                sum += ComputeCoatingPowerWeight(exit.Pdf, reversePdf) * reversePdf;
                float32 exitPdf = 0;
                static_cast<void>(ComputeCoatingInterface(alpha,
                                                          eta,
                                                          -base.DirectionTangent,
                                                          lightTangent,
                                                          true,
                                                          COATING_TRANSMISSION,
                                                          exitPdf));
                sum += ComputeCoatingPowerWeight(base.Pdf, exitPdf) * exitPdf;
            }
        }
    }
    return COATING_PDF_ESTIMATE_WEIGHT * sum +
           (1 - COATING_PDF_ESTIMATE_WEIGHT) / (COATING_REFLECTION_JACOBIAN * math::kPiF);
}
math::Vector3 EvaluateCoatingValue(const CoatingLayer& layer,
                                   math::Vector3 viewTangent,
                                   math::Vector3 lightTangent,
                                   ReferenceBsdfRandomContext random) noexcept
{
    const float32 alpha = layer.Alpha;
    const float32 eta = layer.Eta;
    const float32 thickness = layer.Thickness;
    float32 unusedPdf = 0;
    const float32 reflection =
        ComputeCoatingInterface(alpha, eta, viewTangent, lightTangent, true, COATING_ALL, unusedPdf);
    math::Vector3 result{reflection, reflection, reflection};
    if (HasCoatingSubstrate(layer) == false)
    {
        return result;
    }
    CoatingRandomStream stream(random, COATING_EVALUATION_DOMAIN);
    const CoatingInterfaceSample entrance =
        SampleCoatingInterface(alpha, eta, viewTangent, stream.NextThree(), true, COATING_TRANSMISSION);
    const CoatingInterfaceSample exit =
        SampleCoatingInterface(alpha, eta, lightTangent, stream.NextThree(), false, COATING_TRANSMISSION);
    if (entrance.HasSample == false || exit.HasSample == false)
    {
        return result;
    }
    const float32 entranceWeight = entrance.Value * math::Abs(entrance.DirectionTangent.Z) / entrance.Pdf;
    math::Vector3 weight{entranceWeight, entranceWeight, entranceWeight};
    math::Vector3 directionTangent = entrance.DirectionTangent;
    bool isAtTop = true;
    for (uint32 depth = 0; depth < LUDUS_COATING_MAX_DEPTH; ++depth)
    {
        const float32 maximum = GetCoatingMaximum(weight);
        if (maximum == 0)
        {
            break;
        }
        if (depth > COATING_ROULETTE_START && maximum < COATING_ROULETTE_THRESHOLD)
        {
            if (stream.NextFloat() >= maximum)
            {
                break;
            }
            weight = weight / maximum;
        }
        weight = weight * ComputeCoatingTransmittance(thickness, directionTangent);
        isAtTop = isAtTop == false;
        if (isAtTop == true)
        {
            const CoatingInterfaceSample reflected =
                SampleCoatingInterface(alpha, eta, -directionTangent, stream.NextThree(), true, COATING_REFLECTION);
            if (reflected.HasSample == false)
            {
                break;
            }
            weight = weight * (reflected.Value * math::Abs(reflected.DirectionTangent.Z) / reflected.Pdf);
            directionTangent = reflected.DirectionTangent;
        }
        else
        {
            // Next-event connection through the presampled exit proposal.
            const CoatingSubstrateConnection connection =
                ConnectCoatingSubstrate(layer, -directionTangent, -exit.DirectionTangent);
            const float32 connectionWeight = ComputeCoatingPowerWeight(exit.Pdf, connection.Pdf);
            result =
                result + math::Hadamard(weight, connection.Reflectance) *
                             (connection.Scale * connectionWeight *
                              ComputeCoatingTransmittance(thickness, exit.DirectionTangent) * exit.Value / exit.Pdf);
            const CoatingSubstrateSample base = SampleCoatingSubstrate(layer, -directionTangent, stream.NextThree());
            if (base.HasSample == false)
            {
                break;
            }
            directionTangent = base.DirectionTangent;
            weight = math::Hadamard(weight, base.Weight);
            float32 unusedExitPdf = 0;
            const float32 exitValue = ComputeCoatingInterface(alpha,
                                                              eta,
                                                              -directionTangent,
                                                              lightTangent,
                                                              true,
                                                              COATING_TRANSMISSION,
                                                              unusedExitPdf);
            if (exitValue > 0)
            {
                // Weigh against the exit proposal's density of the same internal direction, the measure of the
                // connection above, so the two strategies' weights sum to one (pbrt-v4 uses the density of the
                // outside direction here).
                float32 exitProposalPdf = 0;
                static_cast<void>(ComputeCoatingInterface(alpha,
                                                          eta,
                                                          lightTangent,
                                                          -directionTangent,
                                                          false,
                                                          COATING_TRANSMISSION,
                                                          exitProposalPdf));
                result = result + weight * (ComputeCoatingTransmittance(thickness, directionTangent) * exitValue *
                                            ComputeCoatingPowerWeight(base.Pdf, exitProposalPdf));
            }
        }
    }
    return result;
}
} // namespace

// Use the coating's single GGX boundary without the substrate. With no competing light proposal,
// retain the complete radiance weight and treat invalid microfacet sides as null events.
ReferenceBsdfSample SampleRoughDielectric(float32 alpha,
                                          float32 relativeEta,
                                          math::Vector3 normalWorld,
                                          math::Vector3 viewWorld,
                                          math::Vector3 samples) noexcept
{
    ReferenceBsdfSample result;
    const CoatingFrame frame = MakeCoatingFrame(normalWorld);
    const math::Vector3 viewTangent = TransformCoatingToTangent(frame, viewWorld);
    const CoatingInterfaceSample sampled =
        SampleCoatingInterface(alpha, relativeEta, viewTangent, samples, true, COATING_ALL);
    if (sampled.HasSample == false)
    {
        return result;
    }
    const float32 weight = sampled.Value * math::Abs(sampled.DirectionTangent.Z) / sampled.Pdf;
    result.Weight = {weight, weight, weight};
    result.Direction = TransformCoatingToWorld(frame, sampled.DirectionTangent);
    result.IsSpecular = true;
    result.Accepted = true;
    return result;
}
bool IsReferenceCoatingSupported(const content::scene_format::MaterialScattering& scattering) noexcept
{
    namespace format = content::scene_format;
    if (format::IsCoatedModel(scattering.Model) == false)
    {
        return true;
    }
    // A coated diffuse is isotropic; a coated conductor's AlphaV is its conductor's own isotropic alpha.
    return (scattering.Model == format::MaterialModel::CoatedConductor || scattering.AlphaU == scattering.AlphaV) &&
           scattering.AlphaU >= LUDUS_COATING_MIN_ALPHA && scattering.CoatingEta >= 1;
}
bool IsCoatingRandomContextValid(ReferenceBsdfRandomContext random) noexcept
{
    return random.Address.Dimension <= COATING_MAX_EVENT;
}
// Normal, outgoing and incident directions deliberately share the same world-space vector type.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
ReferenceBsdfEvaluation EvaluateCoating(const ReferenceBsdf& bsdf,
                                        math::Vector3 normalWorld,
                                        math::Vector3 viewWorld,
                                        math::Vector3 lightWorld,
                                        ReferenceBsdfRandomContext random) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const CoatingFrame frame = MakeCoatingFrame(normalWorld);
    const math::Vector3 viewTangent = TransformCoatingToTangent(frame, viewWorld);
    const math::Vector3 lightTangent = TransformCoatingToTangent(frame, lightWorld);
    if (viewTangent.Z <= 0 || lightTangent.Z <= 0)
    {
        return {};
    }
    const CoatingLayer layer = MakeCoatingLayer(bsdf);
    if (layer.Eta == 1)
    {
        // An index-matched coat neither reflects nor refracts: only the medium's absorption remains.
        const float32 transmittance = ComputeCoatingTransmittance(layer.Thickness, viewTangent) *
                                      ComputeCoatingTransmittance(layer.Thickness, lightTangent);
        if (layer.IsConductor == true)
        {
            const CoatingSubstrateConnection connection = ConnectCoatingSubstrate(layer, viewTangent, lightTangent);
            return {connection.Reflectance * (connection.Scale * transmittance / lightTangent.Z), connection.Pdf};
        }
        return {bsdf.BaseColor * (transmittance / math::kPiF), lightTangent.Z / math::kPiF};
    }
    return {EvaluateCoatingValue(layer, viewTangent, lightTangent, random),
            EvaluateCoatingPdf(layer, viewTangent, lightTangent, random)};
}
// The world-space directions and unit-cube random sample retain the existing BSDF sampling interface.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
ReferenceBsdfSample SampleCoating(const ReferenceBsdf& bsdf,
                                  math::Vector3 normalWorld,
                                  math::Vector3 viewWorld,
                                  math::Vector3 samples,
                                  ReferenceBsdfRandomContext random) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    ReferenceBsdfSample result;
    const CoatingFrame frame = MakeCoatingFrame(normalWorld);
    const math::Vector3 viewTangent = TransformCoatingToTangent(frame, viewWorld);
    if (viewTangent.Z <= 0)
    {
        return result;
    }
    const CoatingLayer layer = MakeCoatingLayer(bsdf);
    const float32 alpha = layer.Alpha;
    const float32 eta = layer.Eta;
    const float32 thickness = layer.Thickness;
    if (eta == 1 && layer.IsConductor == true)
    {
        const CoatingSubstrateSample base = SampleCoatingSubstrate(layer, viewTangent, samples);
        if (base.HasSample == false)
        {
            return result;
        }
        const float32 transmittance = ComputeCoatingTransmittance(thickness, viewTangent) *
                                      ComputeCoatingTransmittance(thickness, base.DirectionTangent);
        result.Direction = TransformCoatingToWorld(frame, base.DirectionTangent);
        result.Evaluation = {base.Connection.Reflectance *
                                 (base.Connection.Scale * transmittance / base.DirectionTangent.Z),
                             base.Pdf};
        result.Weight = base.Weight * transmittance;
        result.MisPdf = base.Pdf;
        result.Accepted = true;
        return result;
    }
    if (eta == 1)
    {
        const math::Vector3 directionTangent = SampleCoatingBase(samples);
        result.Direction = TransformCoatingToWorld(frame, directionTangent);
        result.Evaluation = EvaluateCoating(bsdf, normalWorld, viewWorld, result.Direction, random);
        result.Weight = bsdf.BaseColor * (ComputeCoatingTransmittance(thickness, viewTangent) *
                                          ComputeCoatingTransmittance(thickness, directionTangent));
        result.MisPdf = result.Evaluation.Pdf;
        result.Accepted = result.MisPdf > 0;
        return result;
    }
    CoatingInterfaceSample sampled = SampleCoatingInterface(alpha, eta, viewTangent, samples, true, COATING_ALL);
    if (sampled.HasSample == false || (sampled.IsTransmission == true && HasCoatingSubstrate(layer) == false))
    {
        return result;
    }
    CoatingRandomStream stream(random, COATING_SAMPLE_DOMAIN);
    const float32 entranceWeight = sampled.Value * math::Abs(sampled.DirectionTangent.Z) / sampled.Pdf;
    math::Vector3 weight{entranceWeight, entranceWeight, entranceWeight};
    math::Vector3 directionTangent = sampled.DirectionTangent;
    bool hasExited = sampled.IsTransmission == false;
    bool isAtTop = true;
    for (uint32 depth = 0; hasExited == false && depth < LUDUS_COATING_MAX_DEPTH; ++depth)
    {
        const float32 maximum = GetCoatingMaximum(weight);
        if (maximum == 0 || directionTangent.Z == 0)
        {
            return result;
        }
        if (depth > COATING_ROULETTE_START && maximum < COATING_ROULETTE_THRESHOLD)
        {
            if (stream.NextFloat() >= maximum)
            {
                return result;
            }
            weight = weight / maximum;
        }
        weight = weight * ComputeCoatingTransmittance(thickness, directionTangent);
        isAtTop = isAtTop == false;
        if (isAtTop == false)
        {
            const CoatingSubstrateSample base = SampleCoatingSubstrate(layer, -directionTangent, stream.NextThree());
            if (base.HasSample == false)
            {
                return result;
            }
            directionTangent = base.DirectionTangent;
            weight = math::Hadamard(weight, base.Weight);
        }
        else
        {
            sampled = SampleCoatingInterface(alpha, eta, -directionTangent, stream.NextThree(), true, COATING_ALL);
            if (sampled.HasSample == false)
            {
                return result;
            }
            weight = weight * (sampled.Value * math::Abs(sampled.DirectionTangent.Z) / sampled.Pdf);
            directionTangent = sampled.DirectionTangent;
            hasExited = sampled.IsTransmission;
        }
    }
    if (hasExited == true && directionTangent.Z > 0)
    {
        result.Direction = TransformCoatingToWorld(frame, directionTangent);
        result.Weight = weight;
        result.Evaluation = {weight / math::Dot(normalWorld, result.Direction), 1};
        result.MisPdf = EvaluateCoatingPdf(layer, viewTangent, directionTangent, random);
        result.HasProportionalPdf = true;
        result.Accepted = true;
    }
    return result;
}
} // namespace ludus::graphics::renderer::internal
