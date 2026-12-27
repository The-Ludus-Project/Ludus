#include <ludus/graphics/renderer/reference.hpp>

#include "internal/ggx_albedo_table.h"
#include "internal/reference_coating.h"
#include "internal/reference_conductor.h"
#include "internal/reference_dielectric.h"
#include "internal/reference_polarization.h"
#include "internal/wave_polarization.h"

#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/material_program.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/status.hpp>
#include <ludus/foundation/math/vector.hpp>

// Thanks to Google/Filament, "Physically Based Rendering in Filament", sections
// 4.4 and 5.2.2, https://google.github.io/filament/main/filament.html: preserve L4's
// single-scattering GGX/correlated Smith/Schlick and Fresnel-weighted Lambert.
// Thanks to Eric Heitz, "Sampling the GGX Distribution of Visible Normals",
// JCGT 7(4), 2018, sections 3-4 and Appendix B,
// https://jcgt.org/published/0007/04/01/paper.pdf: use the projected-hemisphere
// construction and matching reflection density with separate tangent-frame widths.
// The diffuse/specular mixture and explicit null-event contract are Ludus choices.
// Thanks to Pharr, Jakob and Humphreys, Physically Based Rendering, 4th ed., section 2.2.3,
// https://pbr-book.org/4ed/Monte_Carlo_Integration/Improving_Efficiency: evaluate the weighted
// sum of both proposal densities after sampling one lobe of the authored Mix.
// Thanks to Christopher Kulla and Alejandro Conty, "Revisiting Physically Based Shading at Imageworks", SIGGRAPH 2017,
// slides 9-18 and the revised appendix,
// https://blog.selfshadow.com/publications/s2017-shading-course/imageworks/s2017_pbs_imageworks_slides_v2.pdf#page=12:
// ReferenceMaterialProfile::MultipleScatteringGgx adds their reciprocal compensation lobe
// (1 - E(mu_o))(1 - E(mu_i)) / (pi (1 - Eavg)) with the multiplier Favg^2 Eavg / (1 - Favg (1 - Eavg)) of the revised
// appendix (page 138). Cosine sampling of the lobe with the probability of the deficit is a Ludus choice; see
// docs/architecture/renderer-systems.md#multiple-scattering-ggx-profile.
namespace ludus::graphics::renderer
{
using namespace foundation;
namespace math = foundation::math;
namespace format = content::scene_format;
namespace internal
{
// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, Physically Based Rendering,
// 4th ed., section 9.3, https://pbr-book.org/4ed/Reflection_Models/Specular_Reflection_and_Transmission:
// evaluate unpolarized complex-IOR Fresnel; RGB optical constants remain a declared proxy.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): incident cosine and optical constants of the Fresnel equation.
float32 ComputeReferenceConductorFresnel(float32 cosine, float32 eta, float32 extinction) noexcept
{
    if (eta == 1 && extinction == 0)
    {
        return 0;
    }
    const float32 cosineSquared = cosine * cosine;
    const float32 sineSquared = 1 - cosineSquared;
    const float32 etaSquared = eta * eta;
    const float32 extinctionSquared = extinction * extinction;
    const float32 difference = etaSquared - extinctionSquared - sineSquared;
    const float32 magnitude = math::Sqrt(difference * difference + 4 * etaSquared * extinctionSquared);
    const float32 realPart = math::Sqrt(math::Max(0.0F, (magnitude + difference) * 0.5F));
    const float32 first = magnitude + cosineSquared;
    const float32 second = 2 * cosine * realPart;
    const float32 perpendicular = (first - second) / (first + second);
    const float32 third = cosineSquared * magnitude + sineSquared * sineSquared;
    const float32 fourth = second * sineSquared;
    const float32 parallel = perpendicular * (third - fourth) / (third + fourth);
    return (perpendicular + parallel) * 0.5F;
}
// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, Physically Based Rendering, 4th edition (2023), sections 9.4
// (Conductor BRDF) and 9.6 (Roughness Using Microfacet Theory),
// https://pbr-book.org/4ed/Reflection_Models/Conductor_BRDF: pbrt-v4's ConductorBxDF reflects specularly when
// TrowbridgeReitzDistribution::EffectivelySmooth holds (both alphas below 1e-3), with the Fresnel reflectance as the
// sample's weight. Ludus adopts the threshold (LUDUS_SMOOTH_INTERFACE_ALPHA) for its optical captures only; see "Smooth
// conductors" in docs/development/render-graph-authoring.md.
bool IsReferenceSmoothConductor(const format::MaterialScattering& scattering) noexcept
{
    return scattering.Model == format::MaterialModel::Conductor &&
           math::Max(scattering.AlphaU, scattering.AlphaV) < format::LUDUS_SMOOTH_INTERFACE_ALPHA;
}
ReferenceBsdfSample
SampleReferenceSmoothConductor(const ReferenceBsdf& bsdf, math::Vector3 normalWorld, math::Vector3 viewWorld) noexcept
{
    ReferenceBsdfSample result;
    const float32 cosine = math::Dot(normalWorld, viewWorld);
    if (cosine <= 0)
    {
        return result;
    }
    math::Vector3 direction{};
    static_cast<void>(math::TryNormalize(normalWorld * (2 * cosine) - viewWorld, direction));
    result.Direction = direction;
    result.Weight = {ComputeReferenceConductorFresnel(cosine, bsdf.Scattering.Eta[0], bsdf.Scattering.K[0]),
                     ComputeReferenceConductorFresnel(cosine, bsdf.Scattering.Eta[1], bsdf.Scattering.K[1]),
                     ComputeReferenceConductorFresnel(cosine, bsdf.Scattering.Eta[2], bsdf.Scattering.K[2])};
    result.Accepted = true;
    result.IsSpecular = true;
    return result;
}
} // namespace internal
namespace
{
/// MetallicRoughness's normal reflectance at Metallic zero, as Evaluate's f0.
constexpr float32 DIELECTRIC_REFLECTANCE = 0.04F;
/// The weight of each RGB channel in a channel mean.
constexpr float32 CHANNEL_MEAN_WEIGHT = 1.0F / 3;
bool Unit(math::Vector3 v) noexcept
{
    if (math::IsFinite(v) == false)
    {
        return false;
    }
    const float32 square = math::Dot(v, v);
    return square >= 0.99999F && square <= 1.00001F;
}
bool Valid(const ReferenceBsdf& b) noexcept
{
    return format::IsMaterialScatteringValid(b.Scattering) == true &&
           internal::IsReferenceCoatingSupported(b.Scattering) == true &&
           internal::IsReferenceDielectricSupported(b.Scattering) == true &&
           (b.Scattering.Model != format::MaterialModel::Program ||
            (b.ProgramOrNull != nullptr && format::IsMaterialProgramValid(*b.ProgramOrNull) == true)) &&
           (b.Profile == ReferenceMaterialProfile::SingleScattering ||
            b.Profile == ReferenceMaterialProfile::MultipleScatteringGgx) &&
           (b.VisibleNormalProposal == ReferenceVisibleNormalProposal::DiskWarp ||
            b.VisibleNormalProposal == ReferenceVisibleNormalProposal::SphericalCap) &&
           math::IsFinite(b.TangentWorld) && math::IsFinite(b.BaseColor) && b.BaseColor.X >= 0 && b.BaseColor.X <= 1 &&
           b.BaseColor.Y >= 0 && b.BaseColor.Y <= 1 && b.BaseColor.Z >= 0 && b.BaseColor.Z <= 1 &&
           math::IsFinite(b.Metallic) && b.Metallic >= 0 && b.Metallic <= 1 && math::IsFinite(b.Roughness) &&
           b.Roughness >= format::MIN_ROUGHNESS && b.Roughness <= 1;
}
math::Vector3 Normalized(math::Vector3 v) noexcept
{
    math::Vector3 result;
    static_cast<void>(math::TryNormalize(v, result));
    return result;
}
struct Basis final
{
    math::Vector3 X, Y, Z;
    explicit Basis(math::Vector3 normal) noexcept
        : X(Normalized(
              math::Cross(math::Abs(normal.Z) < 0.999F ? math::Vector3{0, 0, 1} : math::Vector3{0, 1, 0}, normal))),
          Y(math::Cross(normal, X)), Z(normal)
    {
    }
    Basis(math::Vector3 normalWorld, math::Vector4 authoredWorld) noexcept : Basis(normalWorld)
    {
        const math::Vector3 tangentWorld{authoredWorld.X, authoredWorld.Y, authoredWorld.Z};
        static_cast<void>(math::TryNormalize(tangentWorld - normalWorld * math::Dot(normalWorld, tangentWorld), X));
        Y = math::Cross(normalWorld, X) * (authoredWorld.W < 0 ? -1.0F : 1.0F);
    }
    [[nodiscard]] math::Vector3 Local(math::Vector3 v) const noexcept
    {
        return {math::Dot(v, X), math::Dot(v, Y), math::Dot(v, Z)};
    }
    [[nodiscard]] math::Vector3 World(math::Vector3 v) const noexcept
    {
        return X * v.X + Y * v.Y + Z * v.Z;
    }
};
float32 SpecularProbability(const ReferenceBsdf& b) noexcept
{
    if (b.Scattering.Model == format::MaterialModel::Diffuse)
    {
        return 0;
    }
    if (b.Scattering.Model == format::MaterialModel::DiffuseConductorMix)
    {
        return b.Metallic;
    }
    return b.Scattering.Model == format::MaterialModel::Conductor ||
                   b.Scattering.Model == format::MaterialModel::AnisotropicMetal || b.Metallic == 1
               ? 1.0F
               : 0.5F;
}
float32 GetMicrofacetAlpha(const ReferenceBsdf& bsdf) noexcept
{
    return (format::HasRoughConductorLobe(bsdf.Scattering.Model) == true ||
            bsdf.Scattering.Model == format::MaterialModel::AnisotropicMetal)
               ? bsdf.Scattering.AlphaU
               : bsdf.Roughness * bsdf.Roughness;
}
[[nodiscard]] Basis MakeDirectionalGgxBasis(const ReferenceBsdf& bsdf, math::Vector3 normalWorld) noexcept
{
    Basis basis(normalWorld, bsdf.TangentWorld);
    if (bsdf.Scattering.Model == format::MaterialModel::AnisotropicMetal)
    {
        const float32 rotationRadians = bsdf.Scattering.CoatingThickness * math::kTauF;
        const float32 cosine = math::Cos(rotationRadians);
        const float32 sine = math::Sin(rotationRadians);
        const math::Vector3 tangentWorld = basis.X * cosine + basis.Y * sine;
        basis.Y = basis.Y * cosine - basis.X * sine;
        basis.X = tangentWorld;
    }
    return basis;
}
/// Divisor of Schlick's cosine-weighted average reflectance: 2 * integral of mu (1 - mu)^5 dmu over [0, 1] = 1 / 21.
constexpr float32 SCHLICK_AVERAGE_DIVISOR = 21;
/// Composite Simpson weight of odd nodes, and the divisor of the step.
constexpr float32 SIMPSON_ODD_WEIGHT = 4;
constexpr float32 SIMPSON_DIVISOR = 3;
constexpr uint32 FRESNEL_AVERAGE_INTERVALS = LUDUS_GGX_FRESNEL_AVERAGE_INTERVALS;
static_assert(FRESNEL_AVERAGE_INTERVALS % 2 == 0, "composite Simpson needs an even interval count");
/// Cosine-weighted average Fresnel reflectance Favg = 2 * integral of F(mu) mu dmu per channel, exact for Schlick's
/// approximation and by composite Simpson for complex-IOR conductors (ggx_albedo_table.slang's GPU repeats it).
[[nodiscard]] math::Vector3 ComputeFresnelAverage(const ReferenceBsdf& b, math::Vector3 f0) noexcept
{
    if (format::HasRoughConductorLobe(b.Scattering.Model) == false)
    {
        return f0 + (math::Vector3{1, 1, 1} - f0) * (1 / SCHLICK_AVERAGE_DIVISOR);
    }
    math::Vector3 sum{};
    const float32 step = 1 / float32(FRESNEL_AVERAGE_INTERVALS);
    for (uint32 node = 1; node <= FRESNEL_AVERAGE_INTERVALS; ++node)
    {
        const float32 cosine = float32(node) * step;
        const float32 weight = node == FRESNEL_AVERAGE_INTERVALS ? 1 : (node % 2 == 1 ? SIMPSON_ODD_WEIGHT : 2);
        const math::Vector3 fresnel = {
            internal::ComputeReferenceConductorFresnel(cosine, b.Scattering.Eta[0], b.Scattering.K[0]),
            internal::ComputeReferenceConductorFresnel(cosine, b.Scattering.Eta[1], b.Scattering.K[1]),
            internal::ComputeReferenceConductorFresnel(cosine, b.Scattering.Eta[2], b.Scattering.K[2])};
        sum = sum + fresnel * (weight * 2 * cosine);
    }
    return sum * (step / SIMPSON_DIVISOR);
}
/// Kulla and Conty's compensation lobe for scattering between microfacets, without the cosine.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): GGX alpha, then the view and light cosines.
[[nodiscard]] math::Vector3
EvaluateGgxCompensation(float32 alpha, float32 viewCosine, float32 lightCosine, math::Vector3 fresnelAverage) noexcept
{
    const float32 averageDeficit = internal::LookupGgxAverageDeficit(alpha);
    const float32 averageAlbedo = 1 - averageDeficit;
    if (averageDeficit <= LUDUS_GGX_MINIMUM_AVERAGE_DEFICIT)
    {
        return {};
    }
    const float32 lobe = (1 - internal::LookupGgxDirectionalAlbedo(alpha, viewCosine)) *
                         (1 - internal::LookupGgxDirectionalAlbedo(alpha, lightCosine)) / (math::kPiF * averageDeficit);
    const auto multiplier = [averageAlbedo, averageDeficit](float32 average) noexcept {
        return average * average * averageAlbedo / (1 - average * averageDeficit);
    };
    return math::Vector3{multiplier(fresnelAverage.X), multiplier(fresnelAverage.Y), multiplier(fresnelAverage.Z)} *
           lobe;
}
/// Probability that a GGX-bearing model samples its visible normals; the remainder is cosine sampled. The
/// multiple-scattering profile moves the deficit 1 - E(view) of the GGX proposal to cosine sampling.
[[nodiscard]] float32 GetVisibleNormalProbability(const ReferenceBsdf& b, float32 viewCosine) noexcept
{
    const float32 specular = SpecularProbability(b);
    if (b.Profile != ReferenceMaterialProfile::MultipleScatteringGgx ||
        format::UsesDirectionalGgx(b.Scattering) == true)
    {
        return specular;
    }
    return specular * internal::LookupGgxDirectionalAlbedo(GetMicrofacetAlpha(b), viewCosine);
}
/// Lower bound of the height-correlated Smith visibility denominator; dimensionless, avoids division by zero at
/// grazing view and light.
constexpr float32 SMITH_DENOMINATOR_FLOOR = 1e-6F;
/// GGX distribution, height-correlated Smith visibility and visible-normal reflection density.
struct GgxReflection final
{
    float32 Distribution = 0;
    float32 Visibility = 0;
    float32 Pdf = 0;
};
// NOLINTBEGIN(bugprone-easily-swappable-parameters): GGX alpha, view/light cosines, and normal/half directions.
[[nodiscard]] GgxReflection EvaluateGgxReflection(float32 alpha,
                                                  float32 viewCosine,
                                                  float32 lightCosine,
                                                  math::Vector3 normalWorld,
                                                  math::Vector3 halfWorld) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const float32 alphaSquared = alpha * alpha;
    // Thanks to Romain Guy and Mathias Agopian, "Physically Based Rendering in Filament", section 4.4.2,
    // https://google.github.io/filament/Filament.html#toc4.4.2. The cross product preserves sine squared near
    // the highlight. This matches material_scattering.slang and uses binary32 without Filament's fp16 clamp.
    const float32 halfCosine = math::Clamp(math::Dot(normalWorld, halfWorld), 0.0F, 1.0F);
    const float32 halfSineSquared = halfCosine > 0 ? math::LengthSquared(math::Cross(normalWorld, halfWorld)) : 1.0F;
    const float32 denominator = halfSineSquared + halfCosine * halfCosine * alphaSquared;
    const float32 distribution = alphaSquared / (math::kPiF * denominator * denominator);
    const float32 lambdaView = math::Sqrt(viewCosine * viewCosine * (1 - alphaSquared) + alphaSquared);
    const float32 lambdaLight = math::Sqrt(lightCosine * lightCosine * (1 - alphaSquared) + alphaSquared);
    return
    {
        .Distribution = distribution,
        .Visibility = 0.5F / math::Max(lightCosine * lambdaView + viewCosine * lambdaLight, SMITH_DENOMINATOR_FLOOR),
        .Pdf = distribution / (2 * (viewCosine + lambdaView)),
    };
}
// Thanks to Eric Heitz, "Understanding the Masking-Shadowing Function in Microfacet-Based BRDFs",
// JCGT 3(2), 2014, sections 3.4 and 5.4, https://jcgt.org/published/0003/02/03/paper.pdf:
// stretch Smith's GGX masking in the tangent frame. The reflection Jacobian cancels the view-half cosine
// in the visible-normal PDF as in the isotropic path. This density retains its lower-hemisphere mass.
[[nodiscard]] GgxReflection EvaluateDirectionalGgx(math::Vector2 widths,
                                                   math::Vector3 viewTangent,
                                                   math::Vector3 lightTangent,
                                                   math::Vector3 halfTangent) noexcept
{
    const math::Vector3 scaledHalf{halfTangent.X / widths.X, halfTangent.Y / widths.Y, halfTangent.Z};
    const float32 denominator = math::Dot(scaledHalf, scaledHalf);
    const float32 distribution = 1 / (math::kPiF * widths.X * widths.Y * denominator * denominator);
    const math::Vector3 stretch{widths.X, widths.Y, 1};
    const float32 projectedView = math::Length(math::Hadamard(stretch, viewTangent));
    const float32 projectedLight = math::Length(math::Hadamard(stretch, lightTangent));
    return
    {
        .Distribution = distribution,
        .Visibility = 0.5F / (lightTangent.Z * projectedView + viewTangent.Z * projectedLight),
        .Pdf = distribution / (2 * (viewTangent.Z + projectedView)),
    };
}
/// Reflect the view about a visible GGX normal sampled from a unit-disk point; unnormalized.
[[nodiscard]] math::Vector3
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): GGX alpha, then the unit-disk point's two coordinates.
SampleGgxReflection(const Basis& frame, math::Vector3 view, math::Vector2 widths, float32 diskX, float32 diskY) noexcept
{
    const math::Vector3 localView = frame.Local(view);
    const math::Vector3 stretched = Normalized({widths.X * localView.X, widths.Y * localView.Y, localView.Z});
    const float32 tangentLength = stretched.X * stretched.X + stretched.Y * stretched.Y;
    const math::Vector3 tangent = tangentLength > 0
                                      ? math::Vector3{-stretched.Y, stretched.X, 0} / math::Sqrt(tangentLength)
                                      : math::Vector3{1, 0, 0};
    const math::Vector3 bitangent = math::Cross(stretched, tangent);
    const float32 blend = 0.5F * (1 + stretched.Z);
    const float32 warpedY = (1 - blend) * math::Sqrt(math::Max(0.0F, 1 - diskX * diskX)) + blend * diskY;
    const math::Vector3 hemisphere = tangent * diskX + bitangent * warpedY +
                                     stretched * math::Sqrt(math::Max(0.0F, 1 - diskX * diskX - warpedY * warpedY));
    const math::Vector3 half =
        frame.World(Normalized({widths.X * hemisphere.X, widths.Y * hemisphere.Y, math::Max(0.0F, hemisphere.Z)}));
    return half * (2 * math::Dot(view, half)) - view;
}
// Thanks to Jonathan Dupuy and Anis Benyoub, "Sampling Visible GGX Normals with Spherical Caps",
// High-Performance Graphics 2023, https://arxiv.org/abs/2306.05044 (Listing 1): sample the same
// anisotropic visible-normal density without constructing a tangent basis around the stretched view.
/// Reflect the view about a visible GGX normal sampled from a spherical cap; unnormalized.
[[nodiscard]] math::Vector3 SampleGgxSphericalCapReflection(const Basis& frame,
                                                            math::Vector3 view,
                                                            math::Vector2 widths,
                                                            float32 heightSample,
                                                            float32 azimuthSample) noexcept
{
    const math::Vector3 localView = frame.Local(view);
    const math::Vector3 stretched = Normalized({widths.X * localView.X, widths.Y * localView.Y, localView.Z});
    const float32 angle = math::kTauF * azimuthSample;
    const float32 capZ = (1 - heightSample) * (1 + stretched.Z) - stretched.Z;
    const float32 sine = math::Sqrt(math::Max(0.0F, 1 - capZ * capZ));
    const math::Vector3 hemisphere = math::Vector3{sine * math::Cos(angle), sine * math::Sin(angle), capZ} + stretched;
    const math::Vector3 half =
        frame.World(Normalized({widths.X * hemisphere.X, widths.Y * hemisphere.Y, math::Max(0.0F, hemisphere.Z)}));
    return half * (2 * math::Dot(view, half)) - view;
}
// Thanks to Pharr, Jakob and Humphreys, Physically Based Rendering, 4th ed., sections 2.2.3 and A.5.2,
// https://pbr-book.org/4ed/Monte_Carlo_Integration/Improving_Efficiency and
// https://pbr-book.org/4ed/Sampling_Algorithms/Sampling_Multidimensional_Functions:
// apply mixture PDFs and hemisphere CDF inversion to a reciprocal power basis.
[[nodiscard]] ReferenceBsdfEvaluation
EvaluateProjectBrdf(const ReferenceBsdf& bsdf, float32 viewCosine, float32 lightCosine) noexcept
{
    const float32 viewLightCosine = math::Min(1.0F, viewCosine * lightCosine);
    const float32 clampedLightCosine = math::Min(1.0F, lightCosine);
    float32 value = 0;
    float32 pdf = 0;
    float32 total = 0;
    for (usize lobe = 0; lobe < format::PROJECT_BRDF_LOBE_COUNT; ++lobe)
    {
        const float32 weight = bsdf.Scattering.Eta[lobe];
        const float32 power = (1 - bsdf.Roughness) * bsdf.Scattering.K[lobe];
        const float32 scale = weight * (power + 2) / math::kTauF;
        const float32 viewLightPower =
            power == 0
                ? 1.0F
                : static_cast<float32>(math::Pow(static_cast<float64>(viewLightCosine), static_cast<float64>(power)));
        value += scale * viewLightPower;
        pdf += scale * static_cast<float32>(
                           math::Pow(static_cast<float64>(clampedLightCosine), static_cast<float64>(power + 1)));
        total += weight;
    }
    return {bsdf.BaseColor * (value / total), pdf / total};
}

[[nodiscard]] math::Vector3
SampleProjectBrdf(const ReferenceBsdf& bsdf, const Basis& frame, math::Vector3 sample) noexcept
{
    const float32 firstWeight = bsdf.Scattering.Eta[0];
    const float32 secondWeight = bsdf.Scattering.Eta[1];
    const float32 thirdWeight = bsdf.Scattering.Eta[2];
    const float32 firstTwoWeights = firstWeight + secondWeight;
    const float32 selector = sample.X * (firstTwoWeights + thirdWeight);
    const bool shouldSelectFirst = selector < firstWeight || (secondWeight == 0 && thirdWeight == 0);
    const usize lobe = shouldSelectFirst == true ? 0 : (selector < firstTwoWeights || thirdWeight == 0 ? 1 : 2);
    const float32 power = (1 - bsdf.Roughness) * bsdf.Scattering.K[lobe];
    const float32 cosine =
        static_cast<float32>(math::Pow(static_cast<float64>(1 - sample.Y), 1.0 / static_cast<float64>(power + 2)));
    const float32 radius = math::Sqrt(math::Max(0.0F, 1 - cosine * cosine));
    const float32 angle = math::kTauF * sample.Z;
    return frame.World({radius * math::Cos(angle), radius * math::Sin(angle), cosine});
}

// Closure-program interpreter (content::scene_format::MaterialProgram), the CPU oracle of
// material_program.slang. Thanks to Pharr, Jakob and Humphreys, Physically Based Rendering, 4th ed.,
// section 2.2.3, https://pbr-book.org/4ed/Monte_Carlo_Integration/Improving_Efficiency: the weighted
// lobe mixture f = sum(w_i f_i) is sampled by choosing one lobe in proportion to its selection weight
// and returns the full mixture density sum(s_i p_i) / sum(s_i). The register program and lobe
// vocabulary are Ludus choices; see docs/architecture/renderer-systems.md#material-closure-programs.
/// Lobe weights, roughness and selection weights of one shading point.
struct ProgramMixture final
{
    StaticArray<math::Vector3, format::MAX_MATERIAL_PROGRAM_LOBES> Weights{};
    StaticArray<float32, format::MAX_MATERIAL_PROGRAM_LOBES> Roughness{};
    StaticArray<float32, format::MAX_MATERIAL_PROGRAM_LOBES> Selection{};
    float32 SelectionTotal = 0;
};
[[nodiscard]] math::Vector3 ClampProgramValue(math::Vector3 value) noexcept
{
    const float32 limit = format::MAX_MATERIAL_PROGRAM_CONSTANT;
    return {math::Clamp(value.X, -limit, limit),
            math::Clamp(value.Y, -limit, limit),
            math::Clamp(value.Z, -limit, limit)};
}
[[nodiscard]] ProgramMixture RunMaterialProgram(const ReferenceBsdf& bsdf) noexcept
{
    using format::MaterialProgramOpcode;
    const format::MaterialProgram& program = *bsdf.ProgramOrNull;
    StaticArray<math::Vector3, format::MAX_MATERIAL_PROGRAM_REGISTERS> registers{};
    for (usize index = 0; index < program.InstructionCount; ++index)
    {
        const format::MaterialProgramInstruction& instruction = program.Instructions[index];
        math::Vector3 result{};
        switch (instruction.Opcode)
        {
            case MaterialProgramOpcode::Constant: {
                const StaticArray<float32, format::MATERIAL_PROGRAM_COMPONENTS>& constant =
                    program.Constants[instruction.OperandA];
                result = {constant[0], constant[1], constant[2]};
                break;
            }
            case MaterialProgramOpcode::SurfaceInput:
                result = instruction.OperandA == static_cast<uint8>(format::MaterialProgramInput::BaseColor)
                             ? bsdf.BaseColor
                         : instruction.OperandA == static_cast<uint8>(format::MaterialProgramInput::Roughness)
                             ? math::Vector3{bsdf.Roughness, bsdf.Roughness, bsdf.Roughness}
                             : math::Vector3{bsdf.Metallic, bsdf.Metallic, bsdf.Metallic};
                break;
            case MaterialProgramOpcode::Add:
                result = registers[instruction.OperandA] + registers[instruction.OperandB];
                break;
            case MaterialProgramOpcode::Multiply:
                result = math::Hadamard(registers[instruction.OperandA], registers[instruction.OperandB]);
                break;
            case MaterialProgramOpcode::Lerp:
                result = registers[instruction.OperandA] +
                         math::Hadamard(registers[instruction.OperandB] - registers[instruction.OperandA],
                                        registers[instruction.OperandC]);
                break;
            case MaterialProgramOpcode::OneMinus:
                result = math::Vector3{1, 1, 1} - registers[instruction.OperandA];
                break;
            case MaterialProgramOpcode::Clamp: {
                const math::Vector3 value = registers[instruction.OperandA];
                result = {math::Clamp(value.X, 0.0F, 1.0F),
                          math::Clamp(value.Y, 0.0F, 1.0F),
                          math::Clamp(value.Z, 0.0F, 1.0F)};
                break;
            }
            case MaterialProgramOpcode::None:
                break;
        }
        registers[instruction.Destination] = ClampProgramValue(result);
    }
    ProgramMixture mixture;
    for (usize lobe = 0; lobe < program.LobeCount; ++lobe)
    {
        const format::MaterialProgramLobe& source = program.Lobes[lobe];
        const math::Vector3 weight = registers[source.WeightRegister];
        mixture.Weights[lobe] = {math::Max(weight.X, 0.0F), math::Max(weight.Y, 0.0F), math::Max(weight.Z, 0.0F)};
        mixture.Selection[lobe] = (mixture.Weights[lobe].X + mixture.Weights[lobe].Y + mixture.Weights[lobe].Z) /
                                  static_cast<float32>(format::MATERIAL_RGB_CHANNELS);
        if (source.RoughnessRegister == format::NO_MATERIAL_PROGRAM_REGISTER)
        {
            mixture.Roughness[lobe] = 1;
        }
        else if (source.Operation == format::MaterialLobeOperation::OrenNayar)
        {
            mixture.Roughness[lobe] =
                math::Clamp(registers[source.RoughnessRegister].X, 0.0F, format::MAX_OREN_NAYAR_SIGMA_RADIANS);
        }
        else
        {
            mixture.Roughness[lobe] = math::Clamp(registers[source.RoughnessRegister].X, format::MIN_ROUGHNESS, 1.0F);
        }
        mixture.SelectionTotal += mixture.Selection[lobe];
    }
    return mixture;
}
/// Qualitative Oren-Nayar value without its weight for facet-slope deviation sigma in radians. Thanks to Michael Oren
/// and Shree K. Nayar, "Generalization of Lambert's Reflectance Model", SIGGRAPH '94, pp. 239-246, the qualitative
/// model, https://people.computing.clemson.edu/~ekp/courses/dpa8090/assets/papers/OrenNayar1994.pdf. The product max(0,
/// cos(phi_i - phi_o)) sin(alpha) tan(beta) is evaluated without trigonometry as max(0, l.v - (n.l)(n.v)) divided by
/// the larger of the two cosines: the dot product is sin(theta_i) sin(theta_o) cos(phi_i - phi_o), and the larger
/// cosine belongs to the smaller polar angle beta. material_program.slang evaluates the same operations.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): sigma, the view-light cosine, then the two polar cosines.
[[nodiscard]] float32 EvaluateOrenNayar(float32 sigma, float32 viewLightCosine, float32 nv, float32 nl) noexcept
{
    const float32 sigmaSquared = sigma * sigma;
    const float32 a = 1 - format::LUDUS_MATERIAL_PROGRAM_OREN_NAYAR_A_SCALE * sigmaSquared /
                              (sigmaSquared + format::LUDUS_MATERIAL_PROGRAM_OREN_NAYAR_A_OFFSET);
    const float32 b = format::LUDUS_MATERIAL_PROGRAM_OREN_NAYAR_B_SCALE * sigmaSquared /
                      (sigmaSquared + format::LUDUS_MATERIAL_PROGRAM_OREN_NAYAR_B_OFFSET);
    const float32 tangentCosine = math::Max(0.0F, viewLightCosine - nl * nv);
    return (a + b * tangentCosine / math::Max(nl, nv)) / math::kPiF;
}
/// One lobe's value without its weight, and its own solid-angle density.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): normal, view and light directions, then their cosines,
// in the order of every BSDF evaluation in this file.
[[nodiscard]] ReferenceBsdfEvaluation EvaluateProgramLobe(const format::MaterialProgramLobe& lobe,
                                                          float32 roughness,
                                                          math::Vector3 n,
                                                          math::Vector3 v,
                                                          math::Vector3 l,
                                                          float32 nv,
                                                          float32 nl) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    if (lobe.Operation == format::MaterialLobeOperation::Diffuse)
    {
        const float32 value = 1 / math::kPiF;
        return {{value, value, value}, nl / math::kPiF};
    }
    if (lobe.Operation == format::MaterialLobeOperation::OrenNayar)
    {
        const float32 value = EvaluateOrenNayar(roughness, math::Dot(v, l), nv, nl);
        return {{value, value, value}, nl / math::kPiF};
    }
    if (lobe.Operation == format::MaterialLobeOperation::Conductor)
    {
        const math::Vector3 halfWorld = Normalized(v + l);
        const float32 vh = math::Clamp(math::Dot(v, halfWorld), 0.0F, 1.0F);
        const GgxReflection ggx = EvaluateGgxReflection(roughness * roughness, nv, nl, n, halfWorld);
        const math::Vector3 fresnel = {internal::ComputeReferenceConductorFresnel(vh, lobe.Eta[0], lobe.K[0]),
                                       internal::ComputeReferenceConductorFresnel(vh, lobe.Eta[1], lobe.K[1]),
                                       internal::ComputeReferenceConductorFresnel(vh, lobe.Eta[2], lobe.K[2])};
        return {fresnel * (ggx.Distribution * ggx.Visibility), ggx.Pdf};
    }
    const float32 exponent = (1 - roughness) * lobe.Power;
    const float32 viewLightCosine = math::Min(1.0F, nv * nl);
    const float32 lightCosine = math::Min(1.0F, nl);
    const float32 scale = (exponent + 2) / math::kTauF;
    const float32 value = exponent == 0 ? scale
                                        : scale * static_cast<float32>(math::Pow(static_cast<float64>(viewLightCosine),
                                                                                 static_cast<float64>(exponent)));
    const float32 pdf =
        scale * static_cast<float32>(math::Pow(static_cast<float64>(lightCosine), static_cast<float64>(exponent + 1)));
    return {{value, value, value}, pdf};
}
[[nodiscard]] ReferenceBsdfEvaluation EvaluateMaterialProgram(const ReferenceBsdf& bsdf,
                                                              math::Vector3 n,
                                                              math::Vector3 v,
                                                              math::Vector3 l,
                                                              float32 nv,
                                                              float32 nl) noexcept
{
    const ProgramMixture mixture = RunMaterialProgram(bsdf);
    if (mixture.SelectionTotal <= 0)
    {
        return {};
    }
    ReferenceBsdfEvaluation result;
    for (usize lobe = 0; lobe < bsdf.ProgramOrNull->LobeCount; ++lobe)
    {
        const ReferenceBsdfEvaluation evaluated =
            EvaluateProgramLobe(bsdf.ProgramOrNull->Lobes[lobe], mixture.Roughness[lobe], n, v, l, nv, nl);
        result.Value = result.Value + math::Hadamard(mixture.Weights[lobe], evaluated.Value);
        result.Pdf += mixture.Selection[lobe] * evaluated.Pdf;
    }
    result.Pdf /= mixture.SelectionTotal;
    return result;
}
/// Select one lobe with sample.X in proportion to its selection weight and sample its direction
/// with the remaining two values; unnormalized, and zero for a program without positive weight.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): the view direction, then the three uniform values.
[[nodiscard]] math::Vector3 SampleMaterialProgram(const ReferenceBsdf& bsdf,
                                                  const Basis& frame,
                                                  math::Vector3 view,
                                                  math::Vector3 sample,
                                                  float32 diskX,
                                                  float32 diskY) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const ProgramMixture mixture = RunMaterialProgram(bsdf);
    if (mixture.SelectionTotal <= 0)
    {
        return {};
    }
    const format::MaterialProgram& program = *bsdf.ProgramOrNull;
    const float32 selector = sample.X * mixture.SelectionTotal;
    float32 cumulative = 0;
    usize selected = program.LobeCount;
    // Rounding can leave the selector at the total; the last positive lobe then takes it.
    for (usize lobe = 0; lobe < program.LobeCount; ++lobe)
    {
        if (mixture.Selection[lobe] > 0)
        {
            selected = lobe;
            cumulative += mixture.Selection[lobe];
            if (selector < cumulative)
            {
                break;
            }
        }
    }
    const format::MaterialProgramLobe& lobe = program.Lobes[selected];
    const float32 roughness = mixture.Roughness[selected];
    // Oren-Nayar declares the cosine-weighted proposal of the Lambertian lobe.
    if (lobe.Operation == format::MaterialLobeOperation::Diffuse ||
        lobe.Operation == format::MaterialLobeOperation::OrenNayar)
    {
        return frame.World({diskX, diskY, math::Sqrt(math::Max(0.0F, 1 - sample.Y))});
    }
    if (lobe.Operation == format::MaterialLobeOperation::Conductor)
    {
        const float32 alpha = roughness * roughness;
        return SampleGgxReflection(frame, view, {alpha, alpha}, diskX, diskY);
    }
    const float32 exponent = (1 - roughness) * lobe.Power;
    const float32 cosine =
        static_cast<float32>(math::Pow(static_cast<float64>(1 - sample.Y), 1.0 / static_cast<float64>(exponent + 2)));
    const float32 radius = math::Sqrt(math::Max(0.0F, 1 - cosine * cosine));
    const float32 angle = math::kTauF * sample.Z;
    return frame.World({radius * math::Cos(angle), radius * math::Sin(angle), cosine});
}

/// outSpecularValue receives the single-scattering GGX lobe's part of the value (EvaluateReferenceSpecularLobe).
ReferenceBsdfEvaluation Evaluate(const ReferenceBsdf& b,
                                 math::Vector3 n,
                                 math::Vector3 v,
                                 math::Vector3 l,
                                 math::Vector3& outSpecularValue) noexcept
{
    outSpecularValue = {};
    const float32 nv = math::Dot(n, v);
    const float32 nl = math::Dot(n, l);
    if (nv <= 0 || nl <= 0 || internal::IsReferenceDielectric(b.Scattering.Model) == true)
    {
        return {};
    }
    if (b.Scattering.Model == format::MaterialModel::ProjectBrdf)
    {
        return EvaluateProjectBrdf(b, nv, nl);
    }
    if (b.Scattering.Model == format::MaterialModel::Program)
    {
        return EvaluateMaterialProgram(b, n, v, l, nv, nl);
    }
    const bool isMix = b.Scattering.Model == format::MaterialModel::DiffuseConductorMix;
    if (b.Scattering.Model == format::MaterialModel::Diffuse || (isMix == true && b.Metallic == 0))
    {
        return {b.BaseColor / math::kPiF, nl / math::kPiF};
    }
    const math::Vector3 halfWorld = Normalized(v + l);
    const float32 vh = math::Clamp(math::Dot(v, halfWorld), 0.0F, 1.0F);
    const float32 alpha = GetMicrofacetAlpha(b);
    const bool hasDirectionalGgx = format::UsesDirectionalGgx(b.Scattering);
    GgxReflection ggx;
    if (hasDirectionalGgx == true)
    {
        const Basis frame = MakeDirectionalGgxBasis(b, n);
        ggx = EvaluateDirectionalGgx({alpha, b.Scattering.AlphaV},
                                     frame.Local(v),
                                     frame.Local(l),
                                     frame.Local(halfWorld));
    }
    else
    {
        ggx = EvaluateGgxReflection(alpha, nv, nl, n, halfWorld);
    }
    const float32 distribution = ggx.Distribution;
    const float32 visibility = ggx.Visibility;
    const bool isAnisotropicMetal = b.Scattering.Model == format::MaterialModel::AnisotropicMetal;
    const math::Vector3 f0 = isAnisotropicMetal == true
                                 ? b.BaseColor
                                 : math::Vector3{0.04F, 0.04F, 0.04F} * (1 - b.Metallic) + b.BaseColor * b.Metallic;
    const float32 oneMinus = 1 - vh;
    const float32 square = oneMinus * oneMinus;
    math::Vector3 fresnel = f0 + (math::Vector3{1, 1, 1} - f0) * (square * square * oneMinus);
    if (format::HasRoughConductorLobe(b.Scattering.Model) == true)
    {
        fresnel = {internal::ComputeReferenceConductorFresnel(vh, b.Scattering.Eta[0], b.Scattering.K[0]),
                   internal::ComputeReferenceConductorFresnel(vh, b.Scattering.Eta[1], b.Scattering.K[1]),
                   internal::ComputeReferenceConductorFresnel(vh, b.Scattering.Eta[2], b.Scattering.K[2])};
    }
    const float32 specularPdf = ggx.Pdf;
    const float32 probability = SpecularProbability(b);
    const float32 visibleNormalProbability = GetVisibleNormalProbability(b, nv);
    const float32 pdf = visibleNormalProbability * specularPdf + (1 - visibleNormalProbability) * nl / math::kPiF;
    // Adding the zero compensation of SingleScattering keeps that profile's values bit-identical.
    math::Vector3 compensation{};
    if (b.Profile == ReferenceMaterialProfile::MultipleScatteringGgx && hasDirectionalGgx == false)
    {
        compensation = EvaluateGgxCompensation(alpha, nv, nl, ComputeFresnelAverage(b, f0));
    }
    if (isMix == true)
    {
        outSpecularValue = fresnel * (distribution * visibility * probability);
        return {fresnel * (distribution * visibility * probability) + compensation * probability +
                    b.BaseColor * ((1 - probability) / math::kPiF),
                pdf};
    }
    const float32 diffuseFraction =
        b.Scattering.Model == format::MaterialModel::Conductor || isAnisotropicMetal == true ? 0 : 1 - b.Metallic;
    outSpecularValue = fresnel * (distribution * visibility);
    const math::Vector3 value =
        fresnel * (distribution * visibility) + compensation +
        math::Hadamard(b.BaseColor, math::Vector3{1, 1, 1} - fresnel) * (diffuseFraction / math::kPiF);
    return {value, pdf};
}
ReferenceBsdfEvaluation Evaluate(const ReferenceBsdf& b, math::Vector3 n, math::Vector3 v, math::Vector3 l) noexcept
{
    math::Vector3 specularValue;
    return Evaluate(b, n, v, l, specularValue);
}
} // namespace
namespace internal
{
math::Vector3 EvaluateReferenceSpecularLobe(const ReferenceBsdf& bsdf,
                                            math::Vector3 normal,
                                            math::Vector3 view,
                                            math::Vector3 light) noexcept
{
    math::Vector3 specularValue;
    if (format::IsCoatedModel(bsdf.Scattering.Model) == false)
    {
        static_cast<void>(Evaluate(bsdf, normal, view, light, specularValue));
    }
    return specularValue;
}
math::Vector2 GetReferenceWaveIndex(const ReferenceBsdf& bsdf) noexcept
{
    if (format::HasRoughConductorLobe(bsdf.Scattering.Model) == true &&
        bsdf.Scattering.IndexSpectrum != format::ConductorSpectrum::None && bsdf.WavelengthNanometers > 0)
    {
        const format::ConductorIndex index =
            format::ComputeConductorSpectrumIndex(bsdf.Scattering.IndexSpectrum, bsdf.WavelengthNanometers);
        return {index.Real, index.Extinction};
    }
    if (format::HasRoughConductorLobe(bsdf.Scattering.Model) == true)
    {
        return {(bsdf.Scattering.Eta[0] + bsdf.Scattering.Eta[1] + bsdf.Scattering.Eta[2]) * CHANNEL_MEAN_WEIGHT,
                (bsdf.Scattering.K[0] + bsdf.Scattering.K[1] + bsdf.Scattering.K[2]) * CHANNEL_MEAN_WEIGHT};
    }
    const math::Vector3 reflectance =
        bsdf.Scattering.Model == format::MaterialModel::AnisotropicMetal
            ? bsdf.BaseColor
            : math::Vector3{DIELECTRIC_REFLECTANCE, DIELECTRIC_REFLECTANCE, DIELECTRIC_REFLECTANCE} *
                      (1 - bsdf.Metallic) +
                  bsdf.BaseColor * bsdf.Metallic;
    return ConvertWaveReflectanceToIndex((reflectance.X + reflectance.Y + reflectance.Z) * CHANNEL_MEAN_WEIGHT);
}
} // namespace internal
rhi::RasterStatus EvaluateReferenceBsdf(const ReferenceBsdf& b,
                                        math::Vector3 normal,
                                        math::Vector3 view,
                                        math::Vector3 light,
                                        ReferenceBsdfEvaluation& outEvaluation,
                                        ReferenceBsdfRandomContext random) noexcept
{
    if (Valid(b) == false || Unit(normal) == false || Unit(view) == false || Unit(light) == false ||
        (format::IsCoatedModel(b.Scattering.Model) == true && internal::IsCoatingRandomContextValid(random) == false))
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    const ReferenceBsdfEvaluation result = format::IsCoatedModel(b.Scattering.Model) == true
                                               ? internal::EvaluateCoating(b, normal, view, light, random)
                                               : Evaluate(b, normal, view, light);
    if (math::IsFinite(result.Value) == false || math::IsFinite(result.Pdf) == false || result.Pdf < 0)
    {
        return rhi::RasterStatus::Failed;
    }
    outEvaluation = result;
    return rhi::RasterStatus::Ready;
}
rhi::RasterStatus SampleReferenceBsdf(const ReferenceBsdf& b,
                                      math::Vector3 normal,
                                      math::Vector3 view,
                                      math::Vector3 sample,
                                      ReferenceBsdfSample& outSample,
                                      ReferenceBsdfRandomContext random) noexcept
{
    if (Valid(b) == false || Unit(normal) == false || Unit(view) == false || math::IsFinite(sample) == false ||
        sample.X < 0 || sample.X >= 1 || sample.Y < 0 || sample.Y >= 1 || sample.Z < 0 || sample.Z >= 1 ||
        (format::IsCoatedModel(b.Scattering.Model) == true && internal::IsCoatingRandomContextValid(random) == false))
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    if (format::IsCoatedModel(b.Scattering.Model) == true)
    {
        const ReferenceBsdfSample result = internal::SampleCoating(b, normal, view, sample, random);
        if (math::IsFinite(result.Weight) == false || math::IsFinite(result.MisPdf) == false || result.MisPdf < 0 ||
            math::IsFinite(result.Evaluation.Value) == false)
        {
            return rhi::RasterStatus::Failed;
        }
        outSample = result;
        return rhi::RasterStatus::Ready;
    }
    ReferenceBsdfSample result;
    if (math::Dot(normal, view) <= 0)
    {
        outSample = result;
        return rhi::RasterStatus::Ready;
    }
    if (internal::IsReferenceDielectric(b.Scattering.Model) == true)
    {
        const float32 eta = internal::GetReferenceDielectricIndex(b);
        if (b.Scattering.AlphaU >= format::LUDUS_SMOOTH_INTERFACE_ALPHA && eta != 1)
        {
            result = internal::SampleRoughDielectric(
            {
                .Alpha = b.Scattering.AlphaU,
                .RelativeEta = b.IsViewerInside == true ? 1 / eta : eta,
                .NormalWorld = normal,
                .ViewWorld = view,
                .Samples = sample,
            });
        }
        else
        {
            result = internal::SampleDielectric(b, normal, view, sample.X);
        }
        if (result.Accepted == true && (Unit(result.Direction) == false || math::IsFinite(result.Weight) == false))
        {
            return rhi::RasterStatus::Failed;
        }
        outSample = result;
        return rhi::RasterStatus::Ready;
    }
    const bool hasDirectionalGgx = format::UsesDirectionalGgx(b.Scattering);
    const Basis frame = hasDirectionalGgx == true ? MakeDirectionalGgxBasis(b, normal) : Basis(normal);
    math::Vector3 direction;
    const float32 radius = math::Sqrt(sample.Y);
    const float32 angle = math::kTauF * sample.Z;
    const float32 diskX = radius * math::Cos(angle);
    const float32 diskY = radius * math::Sin(angle);
    if (b.Scattering.Model == format::MaterialModel::ProjectBrdf)
    {
        direction = SampleProjectBrdf(b, frame, sample);
    }
    else if (b.Scattering.Model == format::MaterialModel::Program)
    {
        direction = SampleMaterialProgram(b, frame, view, sample, diskX, diskY);
    }
    else if (sample.X >= GetVisibleNormalProbability(b, math::Dot(normal, view)))
    {
        direction = frame.World({diskX, diskY, math::Sqrt(math::Max(0.0F, 1 - sample.Y))});
    }
    else
    {
        const float32 alpha = GetMicrofacetAlpha(b);
        const float32 alphaV = hasDirectionalGgx == true ? b.Scattering.AlphaV : alpha;
        if (hasDirectionalGgx == true && b.VisibleNormalProposal == ReferenceVisibleNormalProposal::SphericalCap)
        {
            direction = SampleGgxSphericalCapReflection(frame, view, {alpha, alphaV}, sample.Y, sample.Z);
        }
        else
        {
            direction = SampleGgxReflection(frame, view, {alpha, alphaV}, diskX, diskY);
        }
    }
    direction = Normalized(direction);
    if (math::Dot(normal, direction) > 0)
    {
        result.Direction = direction;
        result.Evaluation = Evaluate(b, normal, view, direction);
        if (math::IsFinite(result.Evaluation.Value) == false || math::IsFinite(result.Evaluation.Pdf) == false ||
            result.Evaluation.Pdf <= 0)
        {
            return rhi::RasterStatus::Failed;
        }
        result.Weight = result.Evaluation.Value * (math::Dot(normal, direction) / result.Evaluation.Pdf);
        result.MisPdf = result.Evaluation.Pdf;
        result.Accepted = true;
    }
    outSample = result;
    return rhi::RasterStatus::Ready;
}
ReferenceSurfaceSlab ComputeMetallicRoughnessSlab(math::Vector3 baseColor, float32 metallic, float32 roughness) noexcept
{
    const math::Vector3 dielectric{DIELECTRIC_REFLECTANCE, DIELECTRIC_REFLECTANCE, DIELECTRIC_REFLECTANCE};
    return
    {
        .DiffuseReflectance = baseColor * (1 - metallic),
        .SpecularReflectance = dielectric + (baseColor - dielectric) * metallic,
        .SpecularRoughness = roughness,
    };
}
// Parameter blending after Hillaire and de Rousiers, "Unreal Engine Substrate: Authoring Materials That Matter",
// SIGGRAPH 2023 Advances in Real-Time Rendering, slides 58-62 and 75; see the declaration in reference.hpp.
rhi::RasterStatus CollapseReferenceProgram(const ReferenceBsdf& bsdf, ReferenceSurfaceSlab& outSlab) noexcept
{
    if (bsdf.Scattering.Model != format::MaterialModel::Program || Valid(bsdf) == false)
    {
        return rhi::RasterStatus::InvalidDescription;
    }
    const format::MaterialProgram& program = *bsdf.ProgramOrNull;
    const ProgramMixture mixture = RunMaterialProgram(bsdf);
    ReferenceSurfaceSlab slab;
    float32 roughnessWeight = 0;
    float32 weightedRoughness = 0;
    for (usize lobe = 0; lobe < program.LobeCount; ++lobe)
    {
        const format::MaterialProgramLobe& source = program.Lobes[lobe];
        const math::Vector3 weight = mixture.Weights[lobe];
        const float32 roughness = mixture.Roughness[lobe];
        math::Vector3 specular{};
        switch (source.Operation)
        {
            case format::MaterialLobeOperation::Diffuse:
            case format::MaterialLobeOperation::OrenNayar:
                slab.DiffuseReflectance = slab.DiffuseReflectance + weight;
                continue;
            case format::MaterialLobeOperation::CosinePower:
                if ((1 - roughness) * source.Power == 0)
                {
                    slab.DiffuseReflectance = slab.DiffuseReflectance + weight;
                    continue;
                }
                specular = weight;
                break;
            case format::MaterialLobeOperation::Conductor:
                specular = math::Hadamard(weight,
                                          {internal::ComputeReferenceConductorFresnel(1, source.Eta[0], source.K[0]),
                                           internal::ComputeReferenceConductorFresnel(1, source.Eta[1], source.K[1]),
                                           internal::ComputeReferenceConductorFresnel(1, source.Eta[2], source.K[2])});
                break;
            case format::MaterialLobeOperation::None:
                continue;
        }
        slab.SpecularReflectance = slab.SpecularReflectance + specular;
        const float32 contribution = (specular.X + specular.Y + specular.Z) * CHANNEL_MEAN_WEIGHT;
        roughnessWeight += contribution;
        weightedRoughness += contribution * roughness;
    }
    if (roughnessWeight > 0)
    {
        slab.SpecularRoughness = weightedRoughness / roughnessWeight;
    }
    if (math::IsFinite(slab.DiffuseReflectance) == false || math::IsFinite(slab.SpecularReflectance) == false ||
        math::IsFinite(slab.SpecularRoughness) == false)
    {
        return rhi::RasterStatus::Failed;
    }
    outSlab = slab;
    return rhi::RasterStatus::Ready;
}
} // namespace ludus::graphics::renderer
