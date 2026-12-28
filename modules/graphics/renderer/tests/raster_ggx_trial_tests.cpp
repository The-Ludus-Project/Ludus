#include "../src/internal/ggx_albedo_table.h"
#include "../src/internal/raster_mesh_lights.h"
#include "anisotropic_ltc_trial.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>

namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace internal = ludus::graphics::renderer::internal;

constexpr math::Vector3 NORMAL_WORLD{0, 0, 1};
constexpr math::Vector3 WHITE{1, 1, 1};
constexpr math::Vector3 NEUTRAL_FRESNEL{0.65F, 0.65F, 0.65F};
constexpr math::Vector3 COLORED_FRESNEL{0.95F, 0.65F, 0.24F};
constexpr float64 DEGREES_PER_HALF_TURN = 180;
constexpr uint32 FINE_STRATA = 192;
constexpr uint32 COARSE_STRATA = FINE_STRATA / 2;
constexpr float32 QUADRATURE_RELATIVE_TOLERANCE = 0.002F;
constexpr float32 RADIANCE_ERROR_FLOOR = 0.01F;
constexpr float32 SHAPE_RADIANCE_BUDGET = 0.07F;
constexpr float32 COMPENSATION_BUDGET = 0.10F;
constexpr float32 COMPENSATION_ERROR_FLOOR = 0.001F;
constexpr float32 COLOR_BUDGET = 0.005F;
constexpr float32 MATCHED_IRRADIANCE = 0.25F;
constexpr float32 NORMALIZATION_TOLERANCE = 0.002F;
constexpr usize ROUGHNESS_COUNT = 5;
constexpr usize VIEW_COUNT = 5;
constexpr StaticArray<float32, ROUGHNESS_COUNT> ROUGHNESSES{{0.06F, 0.25F, 0.5F, 0.8F, 1}};
constexpr StaticArray<float32, VIEW_COUNT> VIEWS_DEGREES{{0, 45, 75, 85, 89.75F}};

struct TrialMaterial final
{
    math::Vector3 Reflectance;
    float32 Roughness;
};

struct Radiance final
{
    math::Vector3 Single{};
    math::Vector3 Added{};
};

struct ErrorSummary final
{
    float32 MaximumTotal = 0;
    float32 MaximumAdded = 0;
    float32 MaximumColor = 0;
};

float32 ComputeMaximumChannel(math::Vector3 rgb)
{
    return math::Max(rgb.X, math::Max(rgb.Y, rgb.Z));
}

float32 ComputeChannelSum(math::Vector3 rgb)
{
    return rgb.X + rgb.Y + rgb.Z;
}

math::Vector3 MakeDirectionWorld(float32 degrees)
{
    const float64 angle = static_cast<float64>(degrees) * math::kPi / DEGREES_PER_HALF_TURN;
    return {static_cast<float32>(std::sin(angle)), 0, static_cast<float32>(std::cos(angle))};
}

rr::ReferenceBsdf MakeReferenceMaterial(const TrialMaterial& material, rr::ReferenceMaterialProfile profile)
{
    return { .BaseColor = material.Reflectance, .Metallic = 1, .Roughness = material.Roughness, .Profile = profile };
}

Radiance EvaluateReference(const TrialMaterial& material, math::Vector3 viewWorld, math::Vector3 lightWorld)
{
    rr::ReferenceBsdfEvaluation first;
    rr::ReferenceBsdfEvaluation combined;
    REQUIRE(rr::EvaluateReferenceBsdf(MakeReferenceMaterial(material, rr::ReferenceMaterialProfile::SingleScattering),
                                      NORMAL_WORLD,
                                      viewWorld,
                                      lightWorld,
                                      first) == rhi::RasterStatus::Ready);
    REQUIRE(
        rr::EvaluateReferenceBsdf(MakeReferenceMaterial(material, rr::ReferenceMaterialProfile::MultipleScatteringGgx),
                                  NORMAL_WORLD,
                                  viewWorld,
                                  lightWorld,
                                  combined) == rhi::RasterStatus::Ready);
    return {first.Value, combined.Value - first.Value};
}

float32 ComputeDeficit(float32 roughness, float32 cosine)
{
    return 1 - internal::LookupGgxDirectionalAlbedo(roughness * roughness, cosine);
}

// Thanks to Christopher Kulla and Alejandro Conty, "Revisiting Physically Based Shading at Imageworks",
// SIGGRAPH 2017, slides 9–14 and revised appendix. Use their correlated GGX albedo table, the revised Fresnel
// recurrence and the exact Schlick cosine average. The broad-light trial replaces the incident normalized deficit
// by one, reusing the receiver's existing cosine integral while matching the lobe's uniform-furnace energy.
// https://blog.selfshadow.com/publications/s2017-shading-course/imageworks/s2017_pbs_imageworks_slides_v2.pdf
math::Vector3 ComputeBroadLobeAlbedo(const TrialMaterial& material, float32 cosineView)
{
    constexpr float32 SCHLICK_COSINE_AVERAGE_DIVISOR = 21;
    const float32 averageDeficit = internal::LookupGgxAverageDeficit(material.Roughness * material.Roughness);
    if (averageDeficit <= LUDUS_GGX_MINIMUM_AVERAGE_DEFICIT)
    {
        return {};
    }
    const float32 directionalDeficit = ComputeDeficit(material.Roughness, cosineView);
    const auto computeChannel = [averageDeficit, directionalDeficit](float32 reflectance) {
        const float32 averageFresnel = reflectance + (1 - reflectance) / SCHLICK_COSINE_AVERAGE_DIVISOR;
        return directionalDeficit * averageFresnel * averageFresnel * (1 - averageDeficit) /
               (1 - averageFresnel * averageDeficit);
    };
    return {computeChannel(material.Reflectance.X),
            computeChannel(material.Reflectance.Y),
            computeChannel(material.Reflectance.Z)};
}

struct SurfaceCosines final
{
    float32 View;
    float32 Light;
};

math::Vector3 EvaluatePunctualCompensation(const TrialMaterial& material, const SurfaceCosines& cosines)
{
    const float32 averageDeficit = internal::LookupGgxAverageDeficit(material.Roughness * material.Roughness);
    if (averageDeficit <= LUDUS_GGX_MINIMUM_AVERAGE_DEFICIT)
    {
        return {};
    }
    const float32 projectedDeficit = cosines.Light * ComputeDeficit(material.Roughness, cosines.Light);
    return ComputeBroadLobeAlbedo(material, cosines.View) * (projectedDeficit / (math::kPiF * averageDeficit));
}

float32 ComputeRgbError(math::Vector3 candidate, math::Vector3 reference, float32 floor)
{
    const math::Vector3 difference = candidate - reference;
    return ComputeMaximumChannel({math::Abs(difference.X) / math::Max(floor, reference.X),
                                  math::Abs(difference.Y) / math::Max(floor, reference.Y),
                                  math::Abs(difference.Z) / math::Max(floor, reference.Z)});
}

void RecordError(ErrorSummary& inoutSummary,
                 const Radiance& candidate,
                 const Radiance& reference,
                 bool shouldMeasureAdded = true)
{
    const math::Vector3 total = candidate.Single + candidate.Added;
    const math::Vector3 target = reference.Single + reference.Added;
    inoutSummary.MaximumTotal =
        math::Max(inoutSummary.MaximumTotal, ComputeRgbError(total, target, RADIANCE_ERROR_FLOOR));
    if (shouldMeasureAdded == true)
    {
        inoutSummary.MaximumAdded =
            math::Max(inoutSummary.MaximumAdded,
                      ComputeRgbError(candidate.Added, reference.Added, COMPENSATION_ERROR_FLOOR));
    }
    const float32 candidateSum = ComputeChannelSum(total);
    const float32 referenceSum = ComputeChannelSum(target);
    if (candidateSum >= RADIANCE_ERROR_FLOOR && referenceSum >= RADIANCE_ERROR_FLOOR)
    {
        const math::Vector3 difference = total / candidateSum - target / referenceSum;
        inoutSummary.MaximumColor = math::Max(
            inoutSummary.MaximumColor,
            ComputeMaximumChannel({math::Abs(difference.X), math::Abs(difference.Y), math::Abs(difference.Z)}));
    }
}

void ReportError(const char* family, const ErrorSummary& summary)
{
    const bool isWithinBudget = summary.MaximumTotal <= SHAPE_RADIANCE_BUDGET &&
                                summary.MaximumAdded <= COMPENSATION_BUDGET && summary.MaximumColor <= COLOR_BUDGET;
    WARN(family << " max per-channel total/added relative error and absolute normalized RGB: " << summary.MaximumTotal
                << " / " << summary.MaximumAdded << " / " << summary.MaximumColor << "; quality budget "
                << (isWithinBudget == true ? "met" : "missed"));
}

struct IncidentIntegral final
{
    Radiance Reference;
    float64 Irradiance = 0;
    float64 PrefilteredRadiance = 0;
};

// Solid angle of a rectangle element equals its area times the emitter cosine over squared distance.
// The differential-area integral is independent of the projected LTC polygon and of its clipping.
IncidentIntegral
IntegrateRectangle(const TrialMaterial& material, math::Vector3 viewWorld, math::Vector2 halfSizeMetres, uint32 strata)
{
    constexpr float32 HEIGHT_METRES = 1;
    const float32 stepX = 2 * halfSizeMetres.X / static_cast<float32>(strata);
    const float32 stepY = 2 * halfSizeMetres.Y / static_cast<float32>(strata);
    IncidentIntegral sum{};
    for (uint32 y = 0; y < strata; ++y)
    {
        for (uint32 x = 0; x < strata; ++x)
        {
            const math::Vector3 positionWorld{(static_cast<float32>(x) + 0.5F) * stepX - halfSizeMetres.X,
                                              (static_cast<float32>(y) + 0.5F) * stepY - halfSizeMetres.Y,
                                              HEIGHT_METRES};
            const float32 distanceSquared = math::Dot(positionWorld, positionWorld);
            const math::Vector3 lightWorld = positionWorld / math::Sqrt(distanceSquared);
            const float32 weight = lightWorld.Z * lightWorld.Z * stepX * stepY / distanceSquared;
            const Radiance response = EvaluateReference(material, viewWorld, lightWorld);
            sum.Reference.Single = sum.Reference.Single + response.Single * weight;
            sum.Reference.Added = sum.Reference.Added + response.Added * weight;
            sum.Irradiance += static_cast<float64>(weight);
        }
    }
    return sum;
}

Array<math::Vector4> MakeRectangleRecord(math::Vector2 halfSizeMetres, float32 radiance)
{
    constexpr usize CORNER_COUNT = 4;
    constexpr usize INDEX_COUNT = 6;
    const StaticArray<math::Vector3, CORNER_COUNT> cornersWorld{{
        {-halfSizeMetres.X, -halfSizeMetres.Y, 1},
        {-halfSizeMetres.X, halfSizeMetres.Y, 1},
        {halfSizeMetres.X, halfSizeMetres.Y, 1},
        {halfSizeMetres.X, -halfSizeMetres.Y, 1},
    }};
    constexpr StaticArray<uint32, INDEX_COUNT> INDICES{{0, 1, 2, 0, 2, 3}};
    rr::SceneShaderMaterial emitter;
    emitter.Emission = WHITE * radiance;
    emitter.ShouldRegisterRasterMeshLight = true;
    Array<math::Vector4> words;
    uint32 recordCount = 0;
    REQUIRE(internal::AppendRasterMeshLights(
                {cornersWorld.GetData(), cornersWorld.GetSize(), INDICES.GetData(), INDICES.GetSize()},
                {},
                emitter,
                words,
                recordCount) == rhi::RasterStatus::Ready);
    REQUIRE(recordCount == 1);
    return words;
}

void CheckQuadrature(const IncidentIntegral& coarse, const IncidentIntegral& fine)
{
    CHECK(ComputeRgbError(coarse.Reference.Single, fine.Reference.Single, RADIANCE_ERROR_FLOOR) <
          QUADRATURE_RELATIVE_TOLERANCE);
    CHECK(ComputeRgbError(coarse.Reference.Added, fine.Reference.Added, COMPENSATION_ERROR_FLOOR) <
          QUADRATURE_RELATIVE_TOLERANCE);
    CHECK(math::Abs(coarse.Irradiance / fine.Irradiance - 1) < static_cast<float64>(QUADRATURE_RELATIVE_TOLERANCE));
}

// Thanks to Brian Karis, "Real Shading in Unreal Engine 4", SIGGRAPH 2013, environment prefilter and
// split-sum sections, slides 29–38. Integrate the fixed normal-equals-view mip filter from environment.cpp
// without texel, mip-level or finite-sample error. This isolates the split-sum assumption from map resolution.
// https://cdn2.unrealengine.com/Resources/files/2013SiggraphPresentationsNotes-26915738.pdf
float64 ComputePrefilterDensity(float64 squaredAlpha, float64 cosineReflection)
{
    if (cosineReflection <= 0)
    {
        return 0;
    }
    const float64 cosineSquaredHalf = 0.5 * (1 + cosineReflection);
    const float64 ggxDenominator = 0.5 * (1 - cosineReflection) + squaredAlpha * cosineSquaredHalf;
    // The half-vector reflection Jacobian gives D / 4 before the mip filter applies its cosine weight.
    constexpr float64 REFLECTION_JACOBIAN_DIVISOR = 4;
    return squaredAlpha * cosineReflection /
           (REFLECTION_JACOBIAN_DIVISOR * math::kPi * ggxDenominator * ggxDenominator);
}

float64 IntegratePrefilterMass(float64 squaredAlpha)
{
    // The GGX half-vector CDF reaches the reflected horizon at u = 1 / (1 + alpha²).
    constexpr uint32 NORMALIZATION_STRATA = 2048;
    const float64 step = 1 / (1 + squaredAlpha) / NORMALIZATION_STRATA;
    float64 result = 0;
    for (uint32 index = 0; index < NORMALIZATION_STRATA; ++index)
    {
        const float64 u = (index + 0.5) * step;
        result += 2 * (1 - u) / (1 - u + squaredAlpha * u) - 1;
    }
    return result * step;
}

math::Vector3 EvaluateSplitSum(const TrialMaterial& material, math::Vector3 viewWorld, float64 filteredRadiance)
{
    // Ideal prefilter at the exact roughness, with the shipped DFG fit from renderer_lit.luslh.
    constexpr math::Vector4 OFFSET{1, 0.0425F, 1.04F, -0.04F};
    constexpr math::Vector4 SLOPE{-1, -0.0275F, -0.572F, 0.022F};
    constexpr float32 VIEW_EXPONENT = -9.28F;
    const math::Vector4 coefficients = OFFSET + SLOPE * material.Roughness;
    const float32 approximation =
        math::Min(coefficients.X * coefficients.X, std::exp2(VIEW_EXPONENT * viewWorld.Z)) * coefficients.X +
        coefficients.Y;
    const float32 x = -OFFSET.Z * approximation + coefficients.Z;
    const float32 y = OFFSET.Z * approximation + coefficients.W;
    const float64 alpha = static_cast<float64>(material.Roughness) * static_cast<float64>(material.Roughness);
    return (material.Reflectance * x + WHITE * y) *
           static_cast<float32>(filteredRadiance / IntegratePrefilterMass(alpha * alpha));
}

struct EnvironmentSource final
{
    math::Vector3 CenterWorld;
    float32 RadiusDegrees;
};

// Thanks to Naty Hoffman, "Background: Physically-Based Shading", SIGGRAPH 2010 course notes, sections 2.1–2.2.
// Equal irradiance is verified by a unit Lambertian, then the same angular distributions are fed to the GGX models.
// https://renderwonk.com/publications/s2010-shading-course/hoffman/s2010_physically_based_shading_hoffman_a_notes.pdf
IncidentIntegral
IntegrateEnvironment(const TrialMaterial& material, math::Vector3 viewWorld, EnvironmentSource source, uint32 strata)
{
    constexpr math::Vector3 Y_WORLD{0, 1, 0};
    math::Vector3 tangentWorld;
    REQUIRE(math::TryNormalize(math::Cross(Y_WORLD, source.CenterWorld), tangentWorld) == math::MathStatus::Success);
    const math::Vector3 bitangentWorld = math::Cross(source.CenterWorld, tangentWorld);
    const float64 minCosine = static_cast<float64>(MakeDirectionWorld(source.RadiusDegrees).Z);
    const math::Vector3 reflectionWorld{-viewWorld.X, -viewWorld.Y, viewWorld.Z};
    const float64 alpha = static_cast<float64>(material.Roughness) * static_cast<float64>(material.Roughness);
    const float64 solidAnglePerSample = (1 - minCosine) * math::kTau / (static_cast<float64>(strata) * strata);
    IncidentIntegral sum{};
    for (uint32 y = 0; y < strata; ++y)
    {
        const float64 cosine = minCosine + (1 - minCosine) * (y + 0.5) / strata;
        const float64 sine = std::sqrt(1 - cosine * cosine);
        for (uint32 x = 0; x < strata; ++x)
        {
            const float64 azimuth = math::kTau * (x + 0.5) / strata;
            const math::Vector3 lightWorld = source.CenterWorld * static_cast<float32>(cosine) +
                                             tangentWorld * static_cast<float32>(sine * std::cos(azimuth)) +
                                             bitangentWorld * static_cast<float32>(sine * std::sin(azimuth));
            const float64 cosineReflection = static_cast<float64>(math::Dot(reflectionWorld, lightWorld));
            sum.PrefilteredRadiance += ComputePrefilterDensity(alpha * alpha, cosineReflection) * solidAnglePerSample;
            if (lightWorld.Z > 0)
            {
                const float32 weight = lightWorld.Z * static_cast<float32>(solidAnglePerSample);
                const Radiance response = EvaluateReference(material, viewWorld, lightWorld);
                sum.Reference.Single = sum.Reference.Single + response.Single * weight;
                sum.Reference.Added = sum.Reference.Added + response.Added * weight;
                sum.Irradiance += static_cast<float64>(weight);
            }
        }
    }
    return sum;
}

Radiance NormalizeIncident(const IncidentIntegral& integral)
{
    REQUIRE(integral.Irradiance > 0);
    const float32 radiance = static_cast<float32>(static_cast<float64>(MATCHED_IRRADIANCE) / integral.Irradiance);
    return {integral.Reference.Single * radiance, integral.Reference.Added * radiance};
}

} // namespace

TEST_CASE("Compare raster rough-metal compensation by light family", "[.raster-ggx-trial]")
{
    ErrorSummary punctualErrors;
    ErrorSummary areaErrors;
    ErrorSummary environmentErrors;
    ErrorSummary splitSumErrors;
    for (const math::Vector3& fresnel : {NEUTRAL_FRESNEL, COLORED_FRESNEL})
    {
        for (const float32 roughness : ROUGHNESSES)
        {
            const TrialMaterial material{fresnel, roughness};
            for (const float32 viewDegrees : VIEWS_DEGREES)
            {
                const math::Vector3 viewWorld = MakeDirectionWorld(viewDegrees);
                for (const float32 lightDegrees : {0.0F, -45.0F, -75.0F, -89.75F})
                {
                    CAPTURE(roughness, viewDegrees, lightDegrees, fresnel.X);
                    const math::Vector3 lightWorld = MakeDirectionWorld(lightDegrees);
                    const Radiance bsdf = EvaluateReference(material, viewWorld, lightWorld);
                    const Radiance reference{bsdf.Single * lightWorld.Z, bsdf.Added * lightWorld.Z};
                    const Radiance candidate{
                        reference.Single,
                        EvaluatePunctualCompensation(material, { .View = viewWorld.Z, .Light = lightWorld.Z })};
                    // At a narrow mirror peak, subtracting two rounded binary32 radiances cannot resolve the added
                    // term to the reporting tolerance. Those cases still compare the total.
                    constexpr float32 BINARY32_RELATIVE_PRECISION = 0x1p-23F;
                    const bool shouldMeasureAdded =
                        ComputeMaximumChannel(reference.Single) * BINARY32_RELATIVE_PRECISION <
                        COMPENSATION_ERROR_FLOOR * QUADRATURE_RELATIVE_TOLERANCE;
                    RecordError(punctualErrors, candidate, reference, shouldMeasureAdded);
                }
            }
        }
        // The broad-source controls deliberately use a roughness where the added lobe contributes visible energy.
        for (const float32 roughness : {0.5F, 0.8F, 1.0F})
        {
            const TrialMaterial material{fresnel, roughness};
            for (const float32 viewDegrees : {0.0F, 45.0F, 75.0F, 85.0F})
            {
                const math::Vector3 viewWorld = MakeDirectionWorld(viewDegrees);
                const math::Vector3 broadAlbedo = ComputeBroadLobeAlbedo(material, viewWorld.Z);
                for (const math::Vector2& halfSizeMetres : {math::Vector2{0.65F, 0.65F}, math::Vector2{1.3F, 0.18F}})
                {
                    const IncidentIntegral coarse =
                        IntegrateRectangle(material, viewWorld, halfSizeMetres, COARSE_STRATA);
                    const IncidentIntegral fine = IntegrateRectangle(material, viewWorld, halfSizeMetres, FINE_STRATA);
                    CAPTURE(roughness, viewDegrees, halfSizeMetres.X, fresnel.X);
                    CheckQuadrature(coarse, fine);
                    const Radiance reference = NormalizeIncident(fine);
                    const float32 radiance =
                        static_cast<float32>(static_cast<float64>(MATCHED_IRRADIANCE) / fine.Irradiance);
                    const Array<math::Vector4> record = MakeRectangleRecord(halfSizeMetres, radiance);
                    const BorrowedView<const math::Vector4> words{record.GetData(), record.GetSize()};
                    const math::Vector3 diffuse =
                        internal::EvaluateRasterMeshLight(words, {}, NORMAL_WORLD, viewWorld, WHITE, 0, roughness) -
                        internal::EvaluateRasterMeshLight(words, {}, NORMAL_WORLD, viewWorld, {}, 0, roughness);
                    // The existing diffuse LTC term includes view Fresnel. Divide it out to recover the cosine form
                    // factor.
                    const float32 oneMinusCosine = 1 - viewWorld.Z;
                    const float32 cosineSquare = oneMinusCosine * oneMinusCosine;
                    constexpr float32 DIELECTRIC_FRESNEL = 0.04F;
                    const float32 diffuseWeight =
                        (1 - DIELECTRIC_FRESNEL) * (1 - cosineSquare * cosineSquare * oneMinusCosine);
                    const float32 projectedFormFactor = diffuse.X / diffuseWeight;
                    CHECK(math::Abs(projectedFormFactor / (MATCHED_IRRADIANCE / math::kPiF) - 1) <
                          NORMALIZATION_TOLERANCE);
                    const Radiance candidate{
                        internal::EvaluateRasterMeshLight(words, {}, NORMAL_WORLD, viewWorld, fresnel, 1, roughness),
                        broadAlbedo * projectedFormFactor};
                    RecordError(areaErrors, candidate, reference);
                    if (roughness == 0.8F && viewDegrees == 75 && fresnel.X == COLORED_FRESNEL.X)
                    {
                        WARN("rectangle half-width " << halfSizeMetres.X << " red single/add candidate and reference "
                                                     << candidate.Single.X << " / " << candidate.Added.X << " vs "
                                                     << reference.Single.X << " / " << reference.Added.X);
                    }
                }
                for (const EnvironmentSource source :
                     {EnvironmentSource{MakeDirectionWorld(-35), 4}, EnvironmentSource{MakeDirectionWorld(-35), 42}})
                {
                    const IncidentIntegral coarse = IntegrateEnvironment(material, viewWorld, source, COARSE_STRATA);
                    const IncidentIntegral fine = IntegrateEnvironment(material, viewWorld, source, FINE_STRATA);
                    CAPTURE(roughness, viewDegrees, source.RadiusDegrees, fresnel.X);
                    CheckQuadrature(coarse, fine);
                    const Radiance reference = NormalizeIncident(fine);
                    // Isolate the compensation from any error in the split-sum approximation of the first lobe.
                    const Radiance candidate{reference.Single, broadAlbedo * (MATCHED_IRRADIANCE / math::kPiF)};
                    RecordError(environmentErrors, candidate, reference);
                    // Both caps lie entirely above the receiver horizon. Their projected solid angle also has an
                    // analytic Lambertian value, providing an independent check of the irradiance normalization.
                    const float32 cosineRadius = MakeDirectionWorld(source.RadiusDegrees).Z;
                    const float32 projectedSolidAngle =
                        math::kPiF * source.CenterWorld.Z * (1 - cosineRadius * cosineRadius);
                    CHECK(std::fabs(fine.Irradiance / static_cast<float64>(projectedSolidAngle) - 1) <
                          static_cast<float64>(NORMALIZATION_TOLERANCE));
                    const float64 sourceRadiance = static_cast<float64>(MATCHED_IRRADIANCE) / fine.Irradiance;
                    const Radiance splitSumCandidate{
                        EvaluateSplitSum(material, viewWorld, fine.PrefilteredRadiance * sourceRadiance),
                        candidate.Added};
                    RecordError(splitSumErrors, splitSumCandidate, reference);
                    if (roughness == 0.8F && viewDegrees == 75 && fresnel.X == COLORED_FRESNEL.X)
                    {
                        WARN("environment radius " << source.RadiusDegrees << " red single/add candidate and reference "
                                                   << candidate.Single.X << " / " << candidate.Added.X << " vs "
                                                   << reference.Single.X << " / " << reference.Added.X
                                                   << "; ideal split-sum single " << splitSumCandidate.Single.X);
                    }
                }
            }
        }
    }
    ReportError("punctual (shared single-scatter integral)", punctualErrors);
    ReportError("polygonal (existing single-scatter LTC)", areaErrors);
    ReportError("environment (shared single-scatter integral)", environmentErrors);
    ReportError("environment (ideal split-sum single scatter)", splitSumErrors);
    CHECK(punctualErrors.MaximumTotal < QUADRATURE_RELATIVE_TOLERANCE);
    CHECK(punctualErrors.MaximumAdded < QUADRATURE_RELATIVE_TOLERANCE);
}

TEST_CASE("Measure environment highlight stretch about a fixed mirror axis", "[.raster-ggx-trial]")
{
    constexpr float32 ROUGHNESS = 0.5F;
    constexpr float32 SOURCE_RADIUS_DEGREES = 2;
    constexpr float32 ANGLE_STEP_DEGREES = 2;
    constexpr usize ANGLE_COUNT = 89;
    constexpr float32 CENTER_SAMPLE = static_cast<float32>(ANGLE_COUNT - 1) * 0.5F;
    constexpr uint32 CAP_STRATA = 48;
    constexpr usize PROFILE_COUNT = 3;
    using Profile = StaticArray<float32, ANGLE_COUNT>;
    struct Highlight final
    {
        float32 Peak = 0;
        float32 WidthDegrees = 0;
        float32 IntegratedRadiance = 0;
    };
    const auto measure = [](const Profile& profile) {
        Highlight result;
        usize peakIndex = 0;
        for (usize index = 0; index < profile.GetSize(); ++index)
        {
            if (profile[index] > result.Peak)
            {
                result.Peak = profile[index];
                peakIndex = index;
            }
            const float32 weight = index == 0 || index + 1 == profile.GetSize() ? 0.5F : 1;
            result.IntegratedRadiance +=
                profile[index] * weight * ANGLE_STEP_DEGREES * math::kPiF / static_cast<float32>(DEGREES_PER_HALF_TURN);
        }
        const float32 halfPeak = result.Peak * 0.5F;
        usize lower = peakIndex;
        usize upper = peakIndex;
        while (lower > 0 && profile[lower - 1] >= halfPeak)
        {
            --lower;
        }
        while (upper + 1 < profile.GetSize() && profile[upper + 1] >= halfPeak)
        {
            ++upper;
        }
        REQUIRE(lower > 0);
        REQUIRE(upper + 1 < profile.GetSize());
        const float32 lowFraction = (profile[lower] - halfPeak) / (profile[lower] - profile[lower - 1]);
        const float32 highFraction = (profile[upper] - halfPeak) / (profile[upper] - profile[upper + 1]);
        result.WidthDegrees = (static_cast<float32>(upper - lower) + lowFraction + highFraction) * ANGLE_STEP_DEGREES;
        return result;
    };
    const TrialMaterial material{COLORED_FRESNEL, ROUGHNESS};
    for (const float32 viewDegrees : {0.0F, 75.0F})
    {
        const math::Vector3 viewWorld = MakeDirectionWorld(viewDegrees);
        const math::Vector3 reflectionWorld{-viewWorld.X, 0, viewWorld.Z};
        const math::Vector3 broadAlbedo = ComputeBroadLobeAlbedo(material, viewWorld.Z);
        // Express the fixed mirror axis and its world-space scan axes in the receiver frame of each view.
        // A unit-radiance cap moves around that axis. Fresnel, roughness and source radiance stay fixed.
        constexpr math::Vector3 ACROSS_WORLD{0, 1, 0};
        const math::Vector3 alongWorld{reflectionWorld.Z, 0, -reflectionWorld.X};
        for (const math::Vector3& axisWorld : {alongWorld, ACROSS_WORLD})
        {
            StaticArray<Profile, PROFILE_COUNT> profiles{};
            for (usize index = 0; index < ANGLE_COUNT; ++index)
            {
                const float32 degrees = (static_cast<float32>(index) - CENTER_SAMPLE) * ANGLE_STEP_DEGREES;
                const math::Vector3 directionWorld = MakeDirectionWorld(degrees);
                const EnvironmentSource source{reflectionWorld * directionWorld.Z + axisWorld * directionWorld.X,
                                               SOURCE_RADIUS_DEGREES};
                const IncidentIntegral integral = IntegrateEnvironment(material, viewWorld, source, CAP_STRATA);
                const math::Vector3 added = broadAlbedo * static_cast<float32>(integral.Irradiance / math::kPi);
                profiles[0][index] = ComputeChannelSum(integral.Reference.Single + integral.Reference.Added);
                profiles[1][index] = ComputeChannelSum(integral.Reference.Single + added);
                profiles[2][index] =
                    ComputeChannelSum(EvaluateSplitSum(material, viewWorld, integral.PrefilteredRadiance) + added);
            }
            const Highlight target = measure(profiles[0]);
            const Highlight broad = measure(profiles[1]);
            const Highlight splitSum = measure(profiles[2]);
            WARN("fixed mirror, view " << viewDegrees << " deg, " << (axisWorld.Y == 0 ? "along" : "across")
                                       << ": peak/width/line integral paired profile " << target.Peak << " / "
                                       << target.WidthDegrees << " / " << target.IntegratedRadiance
                                       << ", shared single scatter + broad " << broad.Peak << " / "
                                       << broad.WidthDegrees << " / " << broad.IntegratedRadiance
                                       << ", ideal split-sum + broad " << splitSum.Peak << " / "
                                       << splitSum.WidthDegrees << " / " << splitSum.IntegratedRadiance);
        }
    }
}

TEST_CASE("Compare the bounded anisotropic LTC with independent area and directional quadrature", "[ltc][anisotropy]")
{
    using namespace ludus::renderer_tests::brush;
    const Table table = FitTable();
    for (const float64 view : VIEWS)
    {
        Sweep reference{};
        Sweep prediction{};
        for (usize index = 0; index < BRUSH_COUNT; ++index)
        {
            const Brush brush = BRUSHES[index];
            const float64 expected = IntegrateRectangle(view, brush, 192);
            const float64 baseline = Predict(table, brush, view, false);
            const float64 fitted = Predict(table, brush, view, true);
            reference[index] = expected;
            prediction[index] = fitted;
            const float64 baselineResidual = ComputeDirectionalResidual(table, brush, view, false);
            const float64 fittedResidual = ComputeDirectionalResidual(table, brush, view, true);
            CAPTURE(view, index, expected, baseline, fitted, baselineResidual, fittedResidual);
            CHECK(math::Abs(IntegrateRectangle(view, brush, 96) - expected) < 0.0001 * expected);
            CHECK(fitted > 0);
            if (brush.IsEqual == true)
            {
                CHECK(fitted == baseline);
            }
            else
            {
                // Regression ceilings for trial v1. The stricter admission budget is a separate decision.
                CHECK(fittedResidual < baselineResidual);
                CHECK(fittedResidual < 0.42);
                CHECK(math::Abs(fitted - expected) < 0.70 * expected);
            }
            SUCCEED("LTC " << view << " " << index << " " << expected << " " << baseline << " " << fitted << " "
                           << baselineResidual << " " << fittedResidual);
        }
        CHECK(math::Abs(MeasureAxis(reference) - MeasureAxis(prediction)) < 5);
        SUCCEED("axis " << view << " " << MeasureAxis(reference) << " " << MeasureAxis(prediction));
    }
}
