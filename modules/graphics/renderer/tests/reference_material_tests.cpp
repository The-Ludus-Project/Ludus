#include "anisotropic_ggx_oracle.h"
#include "material_program_fixtures.h"

#include <ludus/content/scene_format/material.h>
#include <ludus/content/scene_format/material_program.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/reference.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <complex>
#include <limits>

using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;

TEST_CASE("Typed diffuse has Lambertian energy and conductor Fresnel preserves complex IOR",
          "[renderer][rt1][materials]")
{
    namespace format = ludus::content::scene_format;
    const math::Vector3 normalWorld{0, 0, 1};
    rr::ReferenceBsdf diffuse;
    diffuse.BaseColor = {0.2F, 0.4F, 0.6F};
    diffuse.Scattering.Model = format::MaterialModel::Diffuse;
    rr::ReferenceBsdfEvaluation evaluated;
    REQUIRE(rr::EvaluateReferenceBsdf(diffuse, normalWorld, normalWorld, normalWorld, evaluated) ==
            rhi::RasterStatus::Ready);
    CHECK(evaluated.Value.X == Catch::Approx(diffuse.BaseColor.X / math::kPiF));
    CHECK(evaluated.Value.Y == Catch::Approx(diffuse.BaseColor.Y / math::kPiF));
    CHECK(evaluated.Pdf == Catch::Approx(1 / math::kPiF));
    for (const float32 lobeSample : {0.0F, 0.5F, 0.999F})
    {
        rr::ReferenceBsdfSample sampled;
        REQUIRE(rr::SampleReferenceBsdf(diffuse, normalWorld, normalWorld, {lobeSample, 0.3F, 0.7F}, sampled) ==
                rhi::RasterStatus::Ready);
        REQUIRE(sampled.Accepted == true);
        CHECK(sampled.Evaluation.Value.X * sampled.Direction.Z / sampled.Evaluation.Pdf ==
              Catch::Approx(diffuse.BaseColor.X));
    }
    rr::ReferenceBsdf conductor;
    conductor.Scattering.Model = format::MaterialModel::Conductor;
    conductor.Scattering.Eta[0] = 1.65746F;
    conductor.Scattering.Eta[1] = 0.880369F;
    conductor.Scattering.Eta[2] = 0.521229F;
    conductor.Scattering.K[0] = 9.223869F;
    conductor.Scattering.K[1] = 6.269523F;
    conductor.Scattering.K[2] = 4.837001F;
    conductor.Scattering.AlphaU = 0.1F;
    conductor.Scattering.AlphaV = 0.1F;
    for (const float32 cosine : {1.0F, 0.6F, 0.1F})
    {
        const float32 sine = math::Sqrt(1 - cosine * cosine);
        const math::Vector3 viewWorld{sine, 0, cosine};
        const math::Vector3 lightWorld{-sine, 0, cosine};
        REQUIRE(rr::EvaluateReferenceBsdf(conductor, normalWorld, viewWorld, lightWorld, evaluated) ==
                rhi::RasterStatus::Ready);
        const float64 alpha = static_cast<float64>(conductor.Scattering.AlphaU);
        const float64 distribution = 1 / (math::kPi * alpha * alpha);
        const float64 smithRoot = std::sqrt(float64(cosine * cosine) * (1 - alpha * alpha) + alpha * alpha);
        const float64 visibility = 1 / (4 * static_cast<float64>(cosine) * smithRoot);
        const StaticArray<float32, format::MATERIAL_RGB_CHANNELS> channels{
            {evaluated.Value.X, evaluated.Value.Y, evaluated.Value.Z}};
        for (usize channel = 0; channel < format::MATERIAL_RGB_CHANNELS; ++channel)
        {
            // Independent complex-amplitude Fresnel oracle, rather than the production real-valued algebra.
            const std::complex<float64> index(static_cast<float64>(conductor.Scattering.Eta[channel]),
                                              static_cast<float64>(conductor.Scattering.K[channel]));
            const std::complex<float64> square = index * index;
            const std::complex<float64> root = std::sqrt(square - float64(1 - cosine * cosine));
            const std::complex<float64> perpendicular = (float64(cosine) - root) / (float64(cosine) + root);
            const std::complex<float64> parallel =
                (square * float64(cosine) - root) / (square * float64(cosine) + root);
            const float64 fresnel = (std::norm(perpendicular) + std::norm(parallel)) * 0.5;
            CHECK(channels[channel] == Catch::Approx(fresnel * distribution * visibility).epsilon(0.00002));
        }
    }
    const rr::ReferenceBsdfEvaluation previous = evaluated;
    conductor.Scattering.AlphaV = 0;
    CHECK(rr::EvaluateReferenceBsdf(conductor, normalWorld, normalWorld, normalWorld, evaluated) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(evaluated.Value == previous.Value);
    conductor.Scattering.AlphaV = conductor.Scattering.AlphaU;
    conductor.Scattering.Eta[0] = std::numeric_limits<float32>::infinity();
    CHECK(rr::EvaluateReferenceBsdf(conductor, normalWorld, normalWorld, normalWorld, evaluated) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(evaluated.Pdf == previous.Pdf);
}

TEST_CASE("Conductor visible-normal sampling preserves its density, null mass and energy", "[renderer][rt1][materials]")
{
    namespace format = ludus::content::scene_format;
    constexpr usize SIDE = 128;
    const math::Vector3 normalWorld{0, 0, 1};
    rr::ReferenceBsdf conductor;
    conductor.BaseColor = {}; // Conductor Fresnel comes from eta/k, not the legacy base colour.
    conductor.Scattering.Model = format::MaterialModel::Conductor;
    conductor.Scattering.AlphaU = 0.6F;
    conductor.Scattering.AlphaV = 0.6F;
    for (usize channel = 0; channel < format::MATERIAL_RGB_CHANNELS; ++channel)
    {
        conductor.Scattering.Eta[channel] = 1.6F;
        conductor.Scattering.K[channel] = 3.0F;
    }
    for (const float32 viewCosine : {1.0F, 0.2F})
    {
        const math::Vector3 viewWorld{math::Sqrt(1 - viewCosine * viewCosine), 0, viewCosine};
        float64 densityIntegral = 0;
        float64 energyIntegral = 0;
        float64 sampledEnergy = 0;
        usize accepted = 0;
        for (usize y = 0; y < SIDE; ++y)
        {
            const float32 cosine = (static_cast<float32>(y) + 0.5F) / static_cast<float32>(SIDE);
            const float32 sine = math::Sqrt(1 - cosine * cosine);
            for (usize x = 0; x < SIDE; ++x)
            {
                const float32 azimuthSample = (static_cast<float32>(x) + 0.5F) / static_cast<float32>(SIDE);
                const float32 angle = math::kTauF * azimuthSample;
                const math::Vector3 lightWorld{sine * math::Cos(angle), sine * math::Sin(angle), cosine};
                rr::ReferenceBsdfEvaluation evaluated;
                REQUIRE(rr::EvaluateReferenceBsdf(conductor, normalWorld, viewWorld, lightWorld, evaluated) ==
                        rhi::RasterStatus::Ready);
                densityIntegral += static_cast<float64>(evaluated.Pdf) * math::kTau;
                energyIntegral += static_cast<float64>(evaluated.Value.X * cosine) * math::kTau;
                rr::ReferenceBsdfSample sampled;
                REQUIRE(rr::SampleReferenceBsdf(conductor,
                                                normalWorld,
                                                viewWorld,
                                                {0.5F, cosine, azimuthSample},
                                                sampled) == rhi::RasterStatus::Ready);
                if (sampled.Accepted == true)
                {
                    ++accepted;
                    rr::ReferenceBsdfEvaluation matched;
                    REQUIRE(rr::EvaluateReferenceBsdf(conductor, normalWorld, viewWorld, sampled.Direction, matched) ==
                            rhi::RasterStatus::Ready);
                    CHECK(matched.Pdf == sampled.Evaluation.Pdf);
                    sampledEnergy += static_cast<float64>(matched.Value.X * sampled.Direction.Z / matched.Pdf);
                }
            }
        }
        const float64 sampleCount = static_cast<float64>(SIDE * SIDE);
        CHECK(math::Abs(densityIntegral / sampleCount - static_cast<float64>(accepted) / sampleCount) < 0.004);
        CHECK(math::Abs(energyIntegral / sampleCount - sampledEnergy / sampleCount) < 0.01);
        CHECK(sampledEnergy / sampleCount <= 1.001);
        CHECK(accepted < SIDE * SIDE);
    }
}

using ludus::renderer_tests::ConvertAnisotropyProbe;
using ludus::renderer_tests::DistributionWidths;
using ludus::renderer_tests::EvaluateAnalyticNormalViewAcceptance;
using ludus::renderer_tests::EvaluateVisibleNormalDensity;
using ludus::renderer_tests::IntegrateReflectionMass;
using ludus::renderer_tests::IntegrateReflectionMassStretched;
using ludus::renderer_tests::MeasureReflectionJacobian;
using ludus::renderer_tests::NormalizeAnisotropyProbe;
using ludus::renderer_tests::ReflectionHemisphereMass;

TEST_CASE("Directional GGX matches the visible-normal reflection measure and brush-frame changes",
          "[renderer][rt1][materials][anisotropy]")
{
    namespace format = ludus::content::scene_format;
    constexpr DistributionWidths WIDTHS{0.25, 0.7};
    const math::Vector3 normalWorld{0, 0, 1};
    rr::ReferenceBsdf conductor;
    conductor.Scattering.Model = format::MaterialModel::Conductor;
    conductor.Scattering.AlphaU = static_cast<float32>(WIDTHS.X);
    conductor.Scattering.AlphaV = static_cast<float32>(WIDTHS.Y);
    conductor.Scattering.K[0] = 3;
    conductor.TangentWorld = {1, 0, 0, 1};
    rr::ReferenceBsdf swapped = conductor;
    swapped.TangentWorld = {0, 1, 0, 1};
    swapped.Scattering.AlphaU = conductor.Scattering.AlphaV;
    swapped.Scattering.AlphaV = conductor.Scattering.AlphaU;
    rr::ReferenceBsdf rotated = conductor;
    rotated.TangentWorld = swapped.TangentWorld;
    rr::ReferenceBsdf mirrored = conductor;
    mirrored.TangentWorld.W = -1;
    for (const float64 viewHeight : {0.5, 0.025})
    {
        const math::Vector3d viewWorld = NormalizeAnisotropyProbe({1, 0.12, viewHeight});
        const math::Vector3d lightWorld = NormalizeAnisotropyProbe({-1, 0.27, viewHeight * 0.8});
        const math::Vector3d halfWorld = NormalizeAnisotropyProbe(viewWorld + lightWorld);
        const float64 expected = EvaluateVisibleNormalDensity(WIDTHS, viewWorld, halfWorld) *
                                 MeasureReflectionJacobian(viewWorld, lightWorld);
        const auto evaluate = [&](const rr::ReferenceBsdf& bsdf) {
            rr::ReferenceBsdfEvaluation result;
            REQUIRE(rr::EvaluateReferenceBsdf(bsdf,
                                              normalWorld,
                                              ConvertAnisotropyProbe(viewWorld),
                                              ConvertAnisotropyProbe(lightWorld),
                                              result) == rhi::RasterStatus::Ready);
            return result;
        };
        const rr::ReferenceBsdfEvaluation original = evaluate(conductor);
        const rr::ReferenceBsdfEvaluation swappedResult = evaluate(swapped);
        const rr::ReferenceBsdfEvaluation rotatedResult = evaluate(rotated);
        const rr::ReferenceBsdfEvaluation mirroredResult = evaluate(mirrored);
        CHECK(original.Pdf == Catch::Approx(expected).epsilon(2e-5));
        CHECK(swappedResult.Pdf == Catch::Approx(original.Pdf).epsilon(2e-6));
        CHECK(swappedResult.Value.X == Catch::Approx(original.Value.X).epsilon(2e-6));
        CHECK(mirroredResult.Pdf == Catch::Approx(original.Pdf).epsilon(2e-6));
        CHECK(mirroredResult.Value.X == Catch::Approx(original.Value.X).epsilon(2e-6));
        CHECK(math::Abs(rotatedResult.Value.X - original.Value.X) > original.Value.X * 0.1F);
        rr::ReferenceBsdf isotropic = conductor;
        isotropic.Scattering.AlphaV = isotropic.Scattering.AlphaU;
        const rr::ReferenceBsdfEvaluation equalWidths = evaluate(isotropic);
        isotropic.TangentWorld = rotated.TangentWorld;
        CHECK(evaluate(isotropic).Pdf == equalWidths.Pdf);
        CHECK(evaluate(isotropic).Value == equalWidths.Value);
    }
}

TEST_CASE("Directional GGX weak white furnace preserves below-surface probability",
          "[renderer][rt1][materials][anisotropy]")
{
    namespace format = ludus::content::scene_format;
    constexpr usize SAMPLING_INTERVALS = 192;
    constexpr float64 QUADRATURE_TOLERANCE = 0.002;
    constexpr float64 ACCEPTANCE_TOLERANCE = 0.007;
    const math::Vector3 normalWorld{0, 0, 1};
    for (const DistributionWidths widths : {DistributionWidths{0.25, 0.7}, DistributionWidths{0.7, 0.7}})
    {
        rr::ReferenceBsdf conductor;
        conductor.Scattering.Model = format::MaterialModel::Conductor;
        conductor.Scattering.AlphaU = static_cast<float32>(widths.X);
        conductor.Scattering.AlphaV = static_cast<float32>(widths.Y);
        conductor.Scattering.K[0] = 3;
        conductor.TangentWorld = {1, 0, 0, 1};
        for (const float64 height : {0.5, 0.025})
        {
            for (const bool isAlongBrush : {false, true})
            {
                const math::Vector3d viewWorld = NormalizeAnisotropyProbe(isAlongBrush ? math::Vector3d{1, 0, height}
                                                                                       : math::Vector3d{0, 1, height});
                const ReflectionHemisphereMass mass = IntegrateReflectionMass(widths, viewWorld);
                usize accepted = 0;
                for (usize row = 0; row < SAMPLING_INTERVALS; ++row)
                {
                    for (usize column = 0; column < SAMPLING_INTERVALS; ++column)
                    {
                        const math::Vector3 uniform{
                            0.5F,
                            (static_cast<float32>(row) + 0.5F) / SAMPLING_INTERVALS,
                            (static_cast<float32>(column) + 0.5F) / SAMPLING_INTERVALS,
                        };
                        rr::ReferenceBsdfSample sampled;
                        REQUIRE(rr::SampleReferenceBsdf(conductor,
                                                        normalWorld,
                                                        ConvertAnisotropyProbe(viewWorld),
                                                        uniform,
                                                        sampled) == rhi::RasterStatus::Ready);
                        if (sampled.Accepted == true)
                        {
                            ++accepted;
                        }
                    }
                }
                const float64 acceptedMass = static_cast<float64>(accepted) / (SAMPLING_INTERVALS * SAMPLING_INTERVALS);
                CAPTURE(widths.X, widths.Y, height, isAlongBrush, mass.Upper, mass.Lower, acceptedMass);
                CHECK(math::Abs(mass.Upper + mass.Lower - 1) < QUADRATURE_TOLERANCE);
                CHECK(math::Abs(acceptedMass - mass.Upper) < ACCEPTANCE_TOLERANCE);
            }
        }
    }
}

TEST_CASE("Directional GGX disk-warp and spherical-cap proposals match analytic normal view and grazing mass",
          "[renderer][rt1][materials][anisotropy]")
{
    namespace format = ludus::content::scene_format;
    constexpr usize SAMPLING_INTERVALS = 256;
    constexpr usize TOTAL_SAMPLES = SAMPLING_INTERVALS * SAMPLING_INTERVALS;
    constexpr float64 QUADRATURE_TOLERANCE = 0.002;
    constexpr float64 NORMAL_ACCEPTANCE_TOLERANCE = 0.005;
    constexpr float64 OBLIQUE_ACCEPTANCE_TOLERANCE = 0.008;
    constexpr float64 DENSITY_TOLERANCE = 1e-5;
    const math::Vector3 normalWorld{0, 0, 1};
    const StaticArray<DistributionWidths, 6> widthPairs{{
        {0.25, 0.7},
        {0.7, 0.25},
        {0.49, 0.51},
        {0.05, 0.95},
        {0.7, 0.7},
        {1.0, 1.0},
    }};
    const StaticArray<rr::ReferenceVisibleNormalProposal, 2> proposals{{
        rr::ReferenceVisibleNormalProposal::DiskWarp,
        rr::ReferenceVisibleNormalProposal::SphericalCap,
    }};

    // Invalid enum value must be rejected explicitly.
    rr::ReferenceBsdf invalid;
    invalid.Scattering.Model = format::MaterialModel::Conductor;
    invalid.Scattering.AlphaU = 0.25F;
    invalid.Scattering.AlphaV = 0.7F;
    invalid.VisibleNormalProposal = static_cast<rr::ReferenceVisibleNormalProposal>(99);
    rr::ReferenceBsdfSample rejectedSample;
    CHECK(rr::SampleReferenceBsdf(invalid, normalWorld, normalWorld, {0.5F, 0.5F, 0.5F}, rejectedSample) ==
          rhi::RasterStatus::InvalidDescription);

    // Analytic normal-view control (Engstad, Elliptic Stretch): P(accepted) = 1 / sqrt((1 + ax^2)(1 + ay^2)).
    for (const DistributionWidths widths : widthPairs)
    {
        const float64 analyticAccepted = EvaluateAnalyticNormalViewAcceptance(widths);
        const float64 analyticNull = 1 - analyticAccepted;
        const DistributionWidths swappedWidths{widths.Y, widths.X};
        CHECK(analyticAccepted == Catch::Approx(EvaluateAnalyticNormalViewAcceptance(swappedWidths)).epsilon(1e-12));
        const ReflectionHemisphereMass stretchedMass = IntegrateReflectionMassStretched(widths, {0, 0, 1});
        CAPTURE(widths.X, widths.Y, analyticAccepted, stretchedMass.Upper, stretchedMass.Lower);
        CHECK(math::Abs(stretchedMass.Upper + stretchedMass.Lower - 1) < QUADRATURE_TOLERANCE);
        CHECK(math::Abs(stretchedMass.Upper - analyticAccepted) < QUADRATURE_TOLERANCE);
        if (widths.X >= 0.2 && widths.Y >= 0.2)
        {
            const ReflectionHemisphereMass sphereMass = IntegrateReflectionMass(widths, {0, 0, 1});
            CHECK(math::Abs(sphereMass.Upper + sphereMass.Lower - 1) < QUADRATURE_TOLERANCE);
            CHECK(math::Abs(sphereMass.Upper - analyticAccepted) < QUADRATURE_TOLERANCE);
        }

        for (const rr::ReferenceVisibleNormalProposal proposal : proposals)
        {
            rr::ReferenceBsdf conductor;
            conductor.Scattering.Model = format::MaterialModel::Conductor;
            conductor.Scattering.AlphaU = static_cast<float32>(widths.X);
            conductor.Scattering.AlphaV = static_cast<float32>(widths.Y);
            conductor.Scattering.K[0] = 3;
            conductor.TangentWorld = {1, 0, 0, 1};
            conductor.VisibleNormalProposal = proposal;

            usize accepted = 0;
            usize nullCount = 0;
            for (usize row = 0; row < SAMPLING_INTERVALS; ++row)
            {
                for (usize column = 0; column < SAMPLING_INTERVALS; ++column)
                {
                    const math::Vector3 uniform{
                        0.5F,
                        (static_cast<float32>(row) + 0.5F) / SAMPLING_INTERVALS,
                        (static_cast<float32>(column) + 0.5F) / SAMPLING_INTERVALS,
                    };
                    rr::ReferenceBsdfSample sampled;
                    REQUIRE(rr::SampleReferenceBsdf(conductor, normalWorld, normalWorld, uniform, sampled) ==
                            rhi::RasterStatus::Ready);
                    if (sampled.Accepted == true)
                    {
                        ++accepted;
                        if (row % 32 == 0 && column % 32 == 0)
                        {
                            rr::ReferenceBsdfEvaluation evaluated;
                            REQUIRE(rr::EvaluateReferenceBsdf(conductor,
                                                              normalWorld,
                                                              normalWorld,
                                                              sampled.Direction,
                                                              evaluated) == rhi::RasterStatus::Ready);
                            CHECK(sampled.Evaluation.Pdf == Catch::Approx(evaluated.Pdf).epsilon(DENSITY_TOLERANCE));
                            CHECK(sampled.Evaluation.Value.X ==
                                  Catch::Approx(evaluated.Value.X).epsilon(DENSITY_TOLERANCE));
                        }
                    }
                    else
                    {
                        ++nullCount;
                    }
                }
            }
            const float64 acceptedFraction = static_cast<float64>(accepted) / TOTAL_SAMPLES;
            const float64 nullFraction = static_cast<float64>(nullCount) / TOTAL_SAMPLES;
            CAPTURE(static_cast<uint32>(proposal), acceptedFraction, nullFraction, analyticAccepted, analyticNull);
            CHECK(accepted + nullCount == TOTAL_SAMPLES);
            CHECK(math::Abs(acceptedFraction - analyticAccepted) < NORMAL_ACCEPTANCE_TOLERANCE);
            CHECK(math::Abs(nullFraction - analyticNull) < NORMAL_ACCEPTANCE_TOLERANCE);
        }
    }

    // Grazing and oblique views along and across the brush across all width regimes.
    for (const DistributionWidths widths : widthPairs)
    {
        for (const float64 height : {0.5, 0.025})
        {
            for (const bool isAlongBrush : {false, true})
            {
                const math::Vector3d viewWorld = NormalizeAnisotropyProbe(isAlongBrush ? math::Vector3d{1, 0, height}
                                                                                       : math::Vector3d{0, 1, height});
                const ReflectionHemisphereMass mass = IntegrateReflectionMassStretched(widths, viewWorld);
                CAPTURE(widths.X, widths.Y, height, isAlongBrush, mass.Upper, mass.Lower);
                CHECK(math::Abs(mass.Upper + mass.Lower - 1) < QUADRATURE_TOLERANCE);
                for (const rr::ReferenceVisibleNormalProposal proposal : proposals)
                {
                    rr::ReferenceBsdf conductor;
                    conductor.Scattering.Model = format::MaterialModel::Conductor;
                    conductor.Scattering.AlphaU = static_cast<float32>(widths.X);
                    conductor.Scattering.AlphaV = static_cast<float32>(widths.Y);
                    conductor.Scattering.K[0] = 3;
                    conductor.TangentWorld = {1, 0, 0, 1};
                    conductor.VisibleNormalProposal = proposal;

                    usize accepted = 0;
                    usize nullCount = 0;
                    for (usize row = 0; row < SAMPLING_INTERVALS; ++row)
                    {
                        for (usize column = 0; column < SAMPLING_INTERVALS; ++column)
                        {
                            const math::Vector3 uniform{
                                0.5F,
                                (static_cast<float32>(row) + 0.5F) / SAMPLING_INTERVALS,
                                (static_cast<float32>(column) + 0.5F) / SAMPLING_INTERVALS,
                            };
                            rr::ReferenceBsdfSample sampled;
                            REQUIRE(rr::SampleReferenceBsdf(conductor,
                                                            normalWorld,
                                                            ConvertAnisotropyProbe(viewWorld),
                                                            uniform,
                                                            sampled) == rhi::RasterStatus::Ready);
                            if (sampled.Accepted == true)
                            {
                                ++accepted;
                            }
                            else
                            {
                                ++nullCount;
                            }
                        }
                    }
                    const float64 acceptedFraction = static_cast<float64>(accepted) / TOTAL_SAMPLES;
                    const float64 nullFraction = static_cast<float64>(nullCount) / TOTAL_SAMPLES;
                    CAPTURE(static_cast<uint32>(proposal), acceptedFraction, nullFraction);
                    CHECK(math::Abs(acceptedFraction - mass.Upper) < OBLIQUE_ACCEPTANCE_TOLERANCE);
                    CHECK(math::Abs(nullFraction - mass.Lower) < OBLIQUE_ACCEPTANCE_TOLERANCE);
                }
            }
        }
    }
}

TEST_CASE("Non-scattering coatings preserve interface and absorption limits", "[renderer][rt1][coating]")
{
    namespace format = ludus::content::scene_format;
    const math::Vector3 normalWorld{0, 0, 1};
    rr::ReferenceBsdf coated;
    coated.Scattering.Model = format::MaterialModel::CoatedDiffuse;
    coated.Scattering.AlphaU = 0.1F;
    coated.Scattering.AlphaV = coated.Scattering.AlphaU;
    coated.BaseColor = {};
    rr::ReferenceBsdfEvaluation evaluation;
    REQUIRE(rr::EvaluateReferenceBsdf(coated, normalWorld, normalWorld, normalWorld, evaluation) ==
            rhi::RasterStatus::Ready);
    const float64 eta = static_cast<float64>(coated.Scattering.CoatingEta);
    const float64 normalFresnel = (eta - 1) * (eta - 1) / ((eta + 1) * (eta + 1));
    const float64 alpha = static_cast<float64>(coated.Scattering.AlphaU);
    CHECK(evaluation.Value.X == Catch::Approx(normalFresnel / (4 * math::kPi * alpha * alpha)).epsilon(0.00002));
    CHECK(evaluation.Value.X == evaluation.Value.Y);
    CHECK(evaluation.Value.X == evaluation.Value.Z);
    coated.BaseColor = {0.2F, 0.4F, 0.6F};
    coated.Scattering.CoatingEta = 1;
    coated.Scattering.CoatingThickness = 0.2F;
    const math::Vector3 viewWorld{0.6F, 0, 0.8F};
    const math::Vector3 lightWorld{0, 0.6F, 0.8F};
    REQUIRE(rr::EvaluateReferenceBsdf(coated, normalWorld, viewWorld, lightWorld, evaluation) ==
            rhi::RasterStatus::Ready);
    const float64 attenuation = std::exp(-2 * static_cast<float64>(coated.Scattering.CoatingThickness) / 0.8);
    CHECK(evaluation.Value.X == Catch::Approx(0.2 * attenuation / math::kPi).epsilon(0.00001));
    CHECK(evaluation.Pdf == Catch::Approx(0.8 / math::kPi));
    rr::ReferenceBsdfSample sampled;
    REQUIRE(rr::SampleReferenceBsdf(coated, normalWorld, viewWorld, {0.5F, 0.36F, 0.25F}, sampled) ==
            rhi::RasterStatus::Ready);
    REQUIRE(sampled.Accepted == true);
    CHECK(sampled.Weight.X == Catch::Approx(0.2 * attenuation).epsilon(0.00001));
    CHECK(sampled.MisPdf == sampled.Evaluation.Pdf);
    CHECK(sampled.HasProportionalPdf == false);
    coated.Scattering.CoatingThickness = 0;
    REQUIRE(rr::EvaluateReferenceBsdf(coated, normalWorld, viewWorld, lightWorld, evaluation) ==
            rhi::RasterStatus::Ready);
    CHECK(evaluation.Value.Z == Catch::Approx(0.6 / math::kPi).epsilon(0.00001));
}

TEST_CASE("A black coating substrate preserves interface reflection and absorbs transmitted proposals",
          "[renderer][rt1][coating]")
{
    namespace format = ludus::content::scene_format;
    const math::Vector3 normalWorld{0, 0, 1};
    rr::ReferenceBsdf coated;
    coated.BaseColor = {};
    coated.Scattering.Model = format::MaterialModel::CoatedDiffuse;
    coated.Scattering.AlphaU = 0.1F;
    coated.Scattering.AlphaV = coated.Scattering.AlphaU;
    constexpr float64 REFLECTION_JACOBIAN = 4;
    constexpr float64 INTERFACE_PDF_WEIGHT = 0.9;
    const float64 alpha = static_cast<float64>(coated.Scattering.AlphaU);
    const float64 uniformDensity = 1 / (REFLECTION_JACOBIAN * math::kPi);
    // The MIS estimate blends the reflection-conditional GGX density with the uniform floor.
    const float64 expectedMisDensity =
        uniformDensity * (INTERFACE_PDF_WEIGHT / (alpha * alpha) + 1 - INTERFACE_PDF_WEIGHT);
    rr::ReferenceBsdfEvaluation evaluated;
    REQUIRE(rr::EvaluateReferenceBsdf(coated, normalWorld, normalWorld, normalWorld, evaluated) ==
            rhi::RasterStatus::Ready);
    CHECK(evaluated.Pdf == Catch::Approx(expectedMisDensity));

    rr::ReferenceBsdfSample sampled;
    REQUIRE(rr::SampleReferenceBsdf(coated, normalWorld, normalWorld, {0, 0, 0}, sampled) == rhi::RasterStatus::Ready);
    REQUIRE(sampled.Accepted == true);
    CHECK(sampled.Direction == normalWorld);
    CHECK(sampled.Weight.X == Catch::Approx(1));
    CHECK(sampled.HasProportionalPdf == true);
    CHECK(sampled.MisPdf == evaluated.Pdf);

    REQUIRE(rr::SampleReferenceBsdf(coated, normalWorld, normalWorld, {0.5F, 0, 0}, sampled) ==
            rhi::RasterStatus::Ready);
    CHECK(sampled.Accepted == false);
    CHECK(sampled.Weight == math::Vector3{});
    CHECK(sampled.MisPdf == 0);
}

TEST_CASE("Coating sampling separates the internal path ratio from the external MIS density",
          "[renderer][rt1][coating]")
{
    namespace format = ludus::content::scene_format;
    const math::Vector3 normalWorld{0, 0, 1};
    rr::ReferenceBsdf coated;
    coated.Scattering.Model = format::MaterialModel::CoatedDiffuse;
    coated.Scattering.AlphaU = 0.1F;
    coated.Scattering.AlphaV = coated.Scattering.AlphaU;
    rr::ReferenceBsdfRandomContext random{{871}, {2, 3, 4}};
    rr::ReferenceBsdfSample sampled;
    REQUIRE(rr::SampleReferenceBsdf(coated, normalWorld, normalWorld, {0, 0.25F, 0.5F}, sampled, random) ==
            rhi::RasterStatus::Ready);
    REQUIRE(sampled.Accepted == true);
    REQUIRE(sampled.HasProportionalPdf == true);
    CHECK(sampled.Weight.X == Catch::Approx(sampled.Evaluation.Value.X * sampled.Direction.Z / sampled.Evaluation.Pdf));
    CHECK(sampled.MisPdf != sampled.Evaluation.Pdf);
    const rr::ReferenceBsdfSample previous = sampled;
    rr::ReferenceBsdfSample replay;
    REQUIRE(rr::SampleReferenceBsdf(coated, normalWorld, normalWorld, {0, 0.25F, 0.5F}, replay, random) ==
            rhi::RasterStatus::Ready);
    CHECK(replay.Weight == sampled.Weight);
    CHECK(replay.MisPdf == sampled.MisPdf);
    usize internalSamples = 0;
    for (uint32 event = 0; event < 16; ++event)
    {
        random.Address.Event = event;
        REQUIRE(rr::SampleReferenceBsdf(coated, normalWorld, normalWorld, {0.9F, 0.25F, 0.5F}, sampled, random) ==
                rhi::RasterStatus::Ready);
        REQUIRE(rr::SampleReferenceBsdf(coated, normalWorld, normalWorld, {0.9F, 0.25F, 0.5F}, replay, random) ==
                rhi::RasterStatus::Ready);
        CHECK(replay.Accepted == sampled.Accepted);
        CHECK(replay.Weight == sampled.Weight);
        CHECK(replay.MisPdf == sampled.MisPdf);
        if (sampled.Accepted == true)
        {
            ++internalSamples;
            CHECK(sampled.HasProportionalPdf == true);
            CHECK(math::IsFinite(sampled.Weight) == true);
            CHECK(sampled.Direction.Z > 0);
        }
    }
    CHECK(internalSamples > 0);
    sampled = previous;
    random.Address.Dimension = 256;
    CHECK(rr::SampleReferenceBsdf(coated, normalWorld, normalWorld, {0.5F, 0.25F, 0.5F}, sampled, random) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(sampled.Weight == previous.Weight);
    coated.Scattering.AlphaV = 0.2F;
    CHECK(rr::SampleReferenceBsdf(coated, normalWorld, normalWorld, {0.5F, 0.25F, 0.5F}, sampled) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(sampled.MisPdf == previous.MisPdf);
    coated.Scattering.AlphaV = coated.Scattering.AlphaU;
    coated.Scattering.AlphaU = 0.0001F;
    coated.Scattering.AlphaV = coated.Scattering.AlphaU;
    rr::ReferenceBsdfEvaluation evaluation{{1, 2, 3}, 1};
    CHECK(rr::EvaluateReferenceBsdf(coated, normalWorld, normalWorld, normalWorld, evaluation) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(evaluation.Value.Z == 3);
}

TEST_CASE("Coating estimates agree with the independent PBRT layered oracle", "[renderer][rt1][coating][oracle]")
{
    namespace format = ludus::content::scene_format;
    // Measured offline against unmodified pbrt-v4 material kernels at
    // b0bdf461ba5dd6504b70ebf0932acc0fe7aa744f: 131072 samples, IOR 1.5,
    // thickness .01, no scattering, depth 10, one internal evaluation sample.
    // Thanks to Pharr, Jakob and Humphreys, PBRT 4e section 14.3, for this independent oracle.
    struct Measurement
    {
        float32 Alpha;
        float32 Reflectance;
        float64 Value;
        float64 ValueError;
        float64 Weight;
        float64 WeightError;
        float64 Density;
        float64 DensityError;
        float64 Accepted;
    };
    constexpr usize CASE_COUNT = 6;
    constexpr StaticArray<Measurement, CASE_COUNT> ORACLE{{
        {0.1F,
         0.2F,
         0.112133193194,
         2.25474559871e-05,
         0.129240344993,
         0.000582959819025,
         1.93225527677,
         0.000133122234252,
         0.66153717041},
        {0.1F,
         0.6F,
         0.196730335636,
         0.000176696746338,
         0.375776747843,
         0.000867400659556,
         1.93225527677,
         0.000133122234252,
         0.688323974609},
        {0.1F,
         0.9F,
         0.301193521474,
         0.000355955495402,
         0.683766575343,
         0.00104433231264,
         1.93225527677,
         0.000133122234252,
         0.827980041504},
        {0.01F,
         0.2F,
         0.0312084743267,
         1.76426053184e-05,
         0.128703819385,
         0.000583538224266,
         0.332826469765,
         4.51051202792e-05,
         0.661376953125},
        {0.01F,
         0.6F,
         0.11769753608,
         0.000180522707737,
         0.384664723049,
         0.000876849778107,
         0.332826469765,
         4.51051202792e-05,
         0.693305969238},
        {0.01F,
         0.9F,
         0.228410981888,
         0.000358162583512,
         0.713778194388,
         0.000973605665431,
         0.332826469765,
         4.51051202792e-05,
         0.863464355469},
    }};
    constexpr uint32 SAMPLE_COUNT = 32768;
    constexpr float64 COUNT = SAMPLE_COUNT;
    constexpr float64 ORACLE_COUNT = 131072;
    constexpr float64 STANDARD_ERRORS = 6;
    constexpr float64 ROUNDING_ALLOWANCE = 0.00001;
    struct Moments
    {
        float64 Sum = 0;
        float64 Squared = 0;
    };
    const auto add = [](Moments& inoutMoments, float64 value) {
        inoutMoments.Sum += value;
        inoutMoments.Squared += value * value;
    };
    const auto error = [](const Moments& moments) {
        const float64 mean = moments.Sum / COUNT;
        return std::sqrt(math::Max(0.0, moments.Squared / COUNT - mean * mean) / COUNT);
    };
    const auto check = [&](const Moments& moments, float64 expected, float64 expectedError) {
        const float64 sampleError = error(moments);
        CHECK(math::Abs(moments.Sum / COUNT - expected) <=
              STANDARD_ERRORS * std::sqrt(sampleError * sampleError + expectedError * expectedError) +
                  ROUNDING_ALLOWANCE);
    };
    const math::Vector3 normalWorld{0, 0, 1};
    const math::Vector3 viewWorld{0.6F, 0, 0.8F};
    const math::Vector3 lightWorld{-0.4F, 0, math::Sqrt(0.84F)};
    for (const Measurement& oracle : ORACLE)
    {
        CAPTURE(oracle.Alpha, oracle.Reflectance);
        rr::ReferenceBsdf coated;
        coated.Scattering.Model = format::MaterialModel::CoatedDiffuse;
        coated.Scattering.AlphaU = oracle.Alpha;
        coated.Scattering.AlphaV = oracle.Alpha;
        coated.BaseColor = {oracle.Reflectance, oracle.Reflectance, oracle.Reflectance};
        Moments values;
        Moments reversed;
        Moments weights;
        Moments densities;
        Moments accepted;
        for (uint32 sample = 0; sample < SAMPLE_COUNT; ++sample)
        {
            rr::ReferenceBsdfRandomContext random{{871}, {2, sample, 0}};
            rr::ReferenceBsdfEvaluation evaluation;
            REQUIRE(rr::EvaluateReferenceBsdf(coated, normalWorld, viewWorld, lightWorld, evaluation, random) ==
                    rhi::RasterStatus::Ready);
            add(values, static_cast<float64>(evaluation.Value.X));
            add(densities, static_cast<float64>(evaluation.Pdf));
            random.Address.Scope = 3;
            REQUIRE(rr::EvaluateReferenceBsdf(coated, normalWorld, lightWorld, viewWorld, evaluation, random) ==
                    rhi::RasterStatus::Ready);
            add(reversed, static_cast<float64>(evaluation.Value.X));
            random.Address.Scope = 2;
            const math::Vector3 proposal{math::SampleFloat01(random.Key, {2, sample, 0}),
                                         math::SampleFloat01(random.Key, {2, sample, 1}),
                                         math::SampleFloat01(random.Key, {2, sample, 2})};
            rr::ReferenceBsdfSample continuation;
            REQUIRE(rr::SampleReferenceBsdf(coated, normalWorld, viewWorld, proposal, continuation, random) ==
                    rhi::RasterStatus::Ready);
            add(weights, continuation.Accepted == true ? static_cast<float64>(continuation.Weight.X) : 0);
            add(accepted, continuation.Accepted == true ? 1 : 0);
        }
        // pbrt-v4's f weights its exit connection by a density in another measure (reference_coating.cpp), so its
        // value is biased; Ludus's corrected value stays within this fraction of it and is reciprocal (below).
        constexpr float64 PBRT_VALUE_BIAS = 0.025;
        CHECK(math::Abs(values.Sum / COUNT - oracle.Value) <= PBRT_VALUE_BIAS * oracle.Value);
        check(weights, oracle.Weight, oracle.WeightError);
        check(densities, oracle.Density, oracle.DensityError);
        check(accepted, oracle.Accepted, std::sqrt(oracle.Accepted * (1 - oracle.Accepted) / ORACLE_COUNT));
        check(reversed, values.Sum / COUNT, error(values));
        CHECK(weights.Sum / COUNT <= 1 + STANDARD_ERRORS * error(weights));
    }
}

namespace
{
namespace coated_conductor
{
namespace format = ludus::content::scene_format;
/// Gold's RGB complex-index proxy: a coloured conductor whose reflectance falls from red to blue.
constexpr StaticArray<float32, format::MATERIAL_RGB_CHANNELS> GOLD_ETA{{0.143F, 0.374F, 1.442F}};
constexpr StaticArray<float32, format::MATERIAL_RGB_CHANNELS> GOLD_K{{3.983F, 2.385F, 1.603F}};
/// Extinction of a white conductor: its Fresnel reflectance stays within 2e-5 of one at every angle, inside a coat of
/// index 1.5 too, so the furnace measures only the layer's own losses.
constexpr float32 WHITE_EXTINCTION = 1000;
/// The coat and conductor controls of a test layer, named so call sites cannot swap them.
struct CoatedConductorLayer final
{
    float32 CoatAlpha = 0;
    float32 ConductorAlpha = 0;
    float32 CoatEta = format::DEFAULT_COATING_ETA;
    float32 Thickness = 0;
};
rr::ReferenceBsdf MakeCoatedConductor(const CoatedConductorLayer& layer)
{
    const float32 coatAlpha = layer.CoatAlpha;
    const float32 conductorAlpha = layer.ConductorAlpha;
    const float32 coatEta = layer.CoatEta;
    const float32 thickness = layer.Thickness;
    rr::ReferenceBsdf coated;
    coated.BaseColor = {}; // The reference layer reads only its scattering fields.
    coated.Scattering.Model = format::MaterialModel::CoatedConductor;
    coated.Scattering.Eta = GOLD_ETA;
    coated.Scattering.K = GOLD_K;
    coated.Scattering.AlphaU = coatAlpha;
    coated.Scattering.AlphaV = conductorAlpha;
    coated.Scattering.CoatingEta = coatEta;
    coated.Scattering.CoatingThickness = thickness;
    return coated;
}
rr::ReferenceBsdf MakeBareConductor(const rr::ReferenceBsdf& coated)
{
    rr::ReferenceBsdf conductor = coated;
    conductor.Scattering.Model = format::MaterialModel::Conductor;
    conductor.Scattering.AlphaU = coated.Scattering.AlphaV;
    conductor.Scattering.CoatingEta = format::DEFAULT_COATING_ETA;
    conductor.Scattering.CoatingThickness = format::DEFAULT_COATING_THICKNESS;
    return conductor;
}
math::Vector3 MakeDirection(float32 cosine, float32 azimuth)
{
    const float32 sine = math::Sqrt(1 - cosine * cosine);
    return {sine * math::Cos(azimuth), sine * math::Sin(azimuth), cosine};
}
/// Sample mean and its standard error.
struct Moments final
{
    float64 Sum = 0;
    float64 Squared = 0;
    float64 Count = 0;
    void Add(float64 value)
    {
        Sum += value;
        Squared += value * value;
        Count += 1;
    }
    [[nodiscard]] float64 GetMean() const
    {
        return Sum / Count;
    }
    [[nodiscard]] float64 GetError() const
    {
        const float64 mean = GetMean();
        return std::sqrt(math::Max(0.0, Squared / Count - mean * mean) / Count);
    }
};
} // namespace coated_conductor
} // namespace

TEST_CASE("A coated conductor with an index-matched coat is the bare conductor attenuated by its medium",
          "[renderer][rt1][coating][coated-conductor]")
{
    namespace format = ludus::content::scene_format;
    using namespace coated_conductor;
    const math::Vector3 normalWorld{0, 0, 1};
    struct DirectionPair
    {
        float32 ViewCosine;
        float32 LightCosine;
        float32 Azimuth;
    };
    // Normal, mirror-adjacent, off-specular and grazing pairs.
    constexpr StaticArray<DirectionPair, 5> PAIRS{{
        {1, 1, 0},
        {0.8F, 0.6F, math::kPiF},
        {0.3F, 0.9F, 2},
        {0.05F, 0.4F, math::kPiF},
        {0.1F, 0.1F, math::kPiF},
    }};
    // Both evaluate the same GGX and Fresnel terms from differently rounded half vectors.
    constexpr float32 RELATIVE_TOLERANCE = 0.0001F;
    for (const float32 conductorAlpha : {0.05F, 0.3F, 0.8F})
    {
        for (const float32 coatAlpha : {format::LUDUS_COATING_MIN_ALPHA, 0.5F})
        {
            for (const float32 thickness : {0.0F, 0.2F})
            {
                CAPTURE(conductorAlpha, coatAlpha, thickness);
                const rr::ReferenceBsdf coated = MakeCoatedConductor(
                    { .CoatAlpha = coatAlpha, .ConductorAlpha = conductorAlpha, .CoatEta = 1, .Thickness = thickness });
                const rr::ReferenceBsdf conductor = MakeBareConductor(coated);
                for (const DirectionPair& pair : PAIRS)
                {
                    CAPTURE(pair.ViewCosine, pair.LightCosine, pair.Azimuth);
                    const math::Vector3 viewWorld = MakeDirection(pair.ViewCosine, 0);
                    const math::Vector3 lightWorld = MakeDirection(pair.LightCosine, pair.Azimuth);
                    rr::ReferenceBsdfEvaluation layered;
                    rr::ReferenceBsdfEvaluation bare;
                    REQUIRE(rr::EvaluateReferenceBsdf(coated, normalWorld, viewWorld, lightWorld, layered) ==
                            rhi::RasterStatus::Ready);
                    REQUIRE(rr::EvaluateReferenceBsdf(conductor, normalWorld, viewWorld, lightWorld, bare) ==
                            rhi::RasterStatus::Ready);
                    // Only the medium's absorption along both directions remains.
                    const float32 attenuation = static_cast<float32>(
                        std::exp(-static_cast<float64>(thickness) / static_cast<float64>(pair.ViewCosine) -
                                 static_cast<float64>(thickness) / static_cast<float64>(pair.LightCosine)));
                    CHECK(layered.Value.X == Catch::Approx(bare.Value.X * attenuation).epsilon(RELATIVE_TOLERANCE));
                    CHECK(layered.Value.Y == Catch::Approx(bare.Value.Y * attenuation).epsilon(RELATIVE_TOLERANCE));
                    CHECK(layered.Value.Z == Catch::Approx(bare.Value.Z * attenuation).epsilon(RELATIVE_TOLERANCE));
                    CHECK(layered.Pdf == Catch::Approx(bare.Pdf).epsilon(RELATIVE_TOLERANCE));
                }
            }
        }
    }
    // The sampled continuation is the conductor's visible-normal proposal, with the same energy and null mass.
    constexpr usize SIDE = 96;
    for (const float32 viewCosine : {1.0F, 0.3F, 0.05F})
    {
        CAPTURE(viewCosine);
        const rr::ReferenceBsdf coated =
            MakeCoatedConductor({ .CoatAlpha = 0.2F, .ConductorAlpha = 0.4F, .CoatEta = 1, .Thickness = 0 });
        const rr::ReferenceBsdf conductor = MakeBareConductor(coated);
        const math::Vector3 viewWorld = MakeDirection(viewCosine, 0);
        float64 layeredEnergy = 0;
        float64 bareEnergy = 0;
        usize layeredAccepted = 0;
        usize bareAccepted = 0;
        for (usize y = 0; y < SIDE; ++y)
        {
            for (usize x = 0; x < SIDE; ++x)
            {
                const math::Vector3 samples{0.5F,
                                            (static_cast<float32>(y) + 0.5F) / static_cast<float32>(SIDE),
                                            (static_cast<float32>(x) + 0.5F) / static_cast<float32>(SIDE)};
                rr::ReferenceBsdfSample layered;
                rr::ReferenceBsdfSample bare;
                REQUIRE(rr::SampleReferenceBsdf(coated, normalWorld, viewWorld, samples, layered) ==
                        rhi::RasterStatus::Ready);
                REQUIRE(rr::SampleReferenceBsdf(conductor, normalWorld, viewWorld, samples, bare) ==
                        rhi::RasterStatus::Ready);
                if (layered.Accepted == true)
                {
                    ++layeredAccepted;
                    layeredEnergy += static_cast<float64>(layered.Weight.X);
                    CHECK(layered.HasProportionalPdf == false);
                    CHECK(layered.MisPdf == layered.Evaluation.Pdf);
                    rr::ReferenceBsdfEvaluation matched;
                    REQUIRE(rr::EvaluateReferenceBsdf(coated, normalWorld, viewWorld, layered.Direction, matched) ==
                            rhi::RasterStatus::Ready);
                    CHECK(matched.Pdf == Catch::Approx(layered.MisPdf).epsilon(RELATIVE_TOLERANCE));
                    CHECK(
                        layered.Weight.X ==
                        Catch::Approx(matched.Value.X * layered.Direction.Z / matched.Pdf).epsilon(RELATIVE_TOLERANCE));
                }
                if (bare.Accepted == true)
                {
                    ++bareAccepted;
                    bareEnergy += static_cast<float64>(bare.Weight.X);
                }
            }
        }
        const float64 count = static_cast<float64>(SIDE * SIDE);
        constexpr float64 ENERGY_TOLERANCE = 0.005;
        constexpr float64 NULL_MASS_TOLERANCE = 0.005;
        CHECK(math::Abs(layeredEnergy - bareEnergy) / count < ENERGY_TOLERANCE);
        CHECK(math::Abs(static_cast<float64>(layeredAccepted) - static_cast<float64>(bareAccepted)) / count <
              NULL_MASS_TOLERANCE);
    }
}

TEST_CASE("A coated white conductor keeps its directional albedo at most one, by evaluation and sampling",
          "[renderer][rt1][coating][coated-conductor]")
{
    using namespace coated_conductor;
    const math::Vector3 normalWorld{0, 0, 1};
    struct Roughness
    {
        float32 Coat;
        float32 Conductor;
    };
    // Near-smooth interfaces lose nothing; rough ones lose single-scattering GGX energy at every internal event.
    constexpr StaticArray<Roughness, 5> ROUGHNESSES{
        {{0.001F, 0.001F}, {0.05F, 0.1F}, {0.05F, 0.6F}, {0.4F, 0.1F}, {0.4F, 0.6F}}};
    constexpr uint32 SAMPLE_COUNT = 32768;
    constexpr float64 STANDARD_ERRORS = 6;
    // A lossless conductor under near-smooth interfaces reflects nearly everything away from grazing view. At grazing
    // view the light leaving the coat does so near its critical angle, where single-scattering microfacet
    // transmission sends tilted-facet refractions below the surface: a coat alpha of 0.001 then loses 8.5% at view
    // cosine 0.1, of which the ten-event walk accounts for 2.6%, and the loss grows with the coat alpha.
    constexpr float64 SMOOTH_MINIMUM_ALBEDO = 0.999;
    constexpr float32 SMOOTH_MINIMUM_VIEW_COSINE = 0.5F;
    // The evaluated and sampled estimators truncate the same walk at different events; measured differences stay
    // below this absolute albedo.
    constexpr float64 TRUNCATION_TOLERANCE = 0.01;
    for (const Roughness& roughness : ROUGHNESSES)
    {
        for (const float32 viewCosine : {1.0F, 0.5F, 0.1F})
        {
            CAPTURE(roughness.Coat, roughness.Conductor, viewCosine);
            rr::ReferenceBsdf coated = MakeCoatedConductor(
            {
                .CoatAlpha = roughness.Coat,
                .ConductorAlpha = roughness.Conductor,
                .CoatEta = 1.5F,
                .Thickness = 0,
            });
            coated.Scattering.Eta = {{1, 1, 1}};
            coated.Scattering.K = {{WHITE_EXTINCTION, WHITE_EXTINCTION, WHITE_EXTINCTION}};
            const math::Vector3 viewWorld = MakeDirection(viewCosine, 0);
            Moments sampled;
            Moments evaluated;
            for (uint32 sample = 0; sample < SAMPLE_COUNT; ++sample)
            {
                rr::ReferenceBsdfRandomContext random{{1376}, {4, sample, 0}};
                const math::Vector3 proposal{math::SampleFloat01(random.Key, {5, sample, 0}),
                                             math::SampleFloat01(random.Key, {5, sample, 1}),
                                             math::SampleFloat01(random.Key, {5, sample, 2})};
                rr::ReferenceBsdfSample continuation;
                REQUIRE(rr::SampleReferenceBsdf(coated, normalWorld, viewWorld, proposal, continuation, random) ==
                        rhi::RasterStatus::Ready);
                if (continuation.Accepted == true)
                {
                    CHECK(continuation.Direction.Z > 0);
                    CHECK(continuation.MisPdf > 0);
                    // The white channels stay equal through the walk.
                    CHECK(continuation.Weight.X == Catch::Approx(continuation.Weight.Z).epsilon(0.0001));
                }
                sampled.Add(continuation.Accepted == true ? static_cast<float64>(continuation.Weight.X) : 0);
                // The evaluated albedo at a cosine-distributed light direction: E[f cos / (cos / pi)] = pi E[f].
                const float32 radius = math::Sqrt(proposal.Y);
                const float32 azimuth = math::kTauF * proposal.Z;
                const math::Vector3 lightWorld{radius * math::Cos(azimuth),
                                               radius * math::Sin(azimuth),
                                               math::Sqrt(1 - proposal.Y)};
                random.Address.Scope = 6;
                rr::ReferenceBsdfEvaluation evaluation;
                REQUIRE(rr::EvaluateReferenceBsdf(coated, normalWorld, viewWorld, lightWorld, evaluation, random) ==
                        rhi::RasterStatus::Ready);
                CHECK(evaluation.Pdf > 0);
                evaluated.Add(static_cast<float64>(evaluation.Value.X) * math::kPi);
            }
            CAPTURE(sampled.GetMean(), sampled.GetError(), evaluated.GetMean(), evaluated.GetError());
            CHECK(sampled.GetMean() <= 1 + STANDARD_ERRORS * sampled.GetError());
            CHECK(evaluated.GetMean() <= 1 + STANDARD_ERRORS * evaluated.GetError());
            CHECK(math::Abs(evaluated.GetMean() - sampled.GetMean()) <=
                  TRUNCATION_TOLERANCE + STANDARD_ERRORS * std::sqrt(evaluated.GetError() * evaluated.GetError() +
                                                                     sampled.GetError() * sampled.GetError()));
            if (roughness.Coat < 0.01F && roughness.Conductor < 0.01F && viewCosine >= SMOOTH_MINIMUM_VIEW_COSINE)
            {
                CHECK(sampled.GetMean() >= SMOOTH_MINIMUM_ALBEDO);
            }
        }
    }
}

TEST_CASE("A coated coloured conductor is reciprocal across grazing angles and roughness",
          "[renderer][rt1][coating][coated-conductor]")
{
    using namespace coated_conductor;
    const math::Vector3 normalWorld{0, 0, 1};
    struct Case
    {
        float32 CoatAlpha;
        float32 ConductorAlpha;
        float32 ViewCosine;
        float32 LightCosine;
        float32 Azimuth;
    };
    constexpr StaticArray<Case, 7> CASES{{
        {0.3F, 0.5F, 0.95F, 0.9F, math::kPiF},
        {0.05F, 0.1F, 0.9F, 0.3F, math::kPiF},
        {0.05F, 0.1F, 0.05F, 0.6F, 2.2F},
        {0.3F, 0.5F, 0.15F, 0.15F, 0.4F},
        {0.3F, 0.5F, 0.7F, 0.08F, math::kPiF},
        {0.6F, 0.05F, 0.95F, 0.2F, 1},
        {0.6F, 0.05F, 0.1F, 0.4F, math::kPiF},
    }};
    constexpr uint32 SAMPLE_COUNT = 32768;
    constexpr float64 STANDARD_ERRORS = 6;
    constexpr float64 ROUNDING_ALLOWANCE = 0.00001;
    for (const Case& reciprocity : CASES)
    {
        CAPTURE(reciprocity.CoatAlpha,
                reciprocity.ConductorAlpha,
                reciprocity.ViewCosine,
                reciprocity.LightCosine,
                reciprocity.Azimuth);
        const rr::ReferenceBsdf coated = MakeCoatedConductor(
        {
            .CoatAlpha = reciprocity.CoatAlpha,
            .ConductorAlpha = reciprocity.ConductorAlpha,
            .CoatEta = 1.5F,
            .Thickness = 0.01F,
        });
        const math::Vector3 viewWorld = MakeDirection(reciprocity.ViewCosine, 0);
        const math::Vector3 lightWorld = MakeDirection(reciprocity.LightCosine, reciprocity.Azimuth);
        StaticArray<Moments, format::MATERIAL_RGB_CHANNELS> forward{};
        StaticArray<Moments, format::MATERIAL_RGB_CHANNELS> reversed{};
        for (uint32 sample = 0; sample < SAMPLE_COUNT; ++sample)
        {
            rr::ReferenceBsdfRandomContext random{{1376}, {7, sample, 0}};
            rr::ReferenceBsdfEvaluation evaluation;
            REQUIRE(rr::EvaluateReferenceBsdf(coated, normalWorld, viewWorld, lightWorld, evaluation, random) ==
                    rhi::RasterStatus::Ready);
            forward[0].Add(static_cast<float64>(evaluation.Value.X));
            forward[1].Add(static_cast<float64>(evaluation.Value.Y));
            forward[2].Add(static_cast<float64>(evaluation.Value.Z));
            random.Address.Scope = 8;
            REQUIRE(rr::EvaluateReferenceBsdf(coated, normalWorld, lightWorld, viewWorld, evaluation, random) ==
                    rhi::RasterStatus::Ready);
            reversed[0].Add(static_cast<float64>(evaluation.Value.X));
            reversed[1].Add(static_cast<float64>(evaluation.Value.Y));
            reversed[2].Add(static_cast<float64>(evaluation.Value.Z));
        }
        for (usize channel = 0; channel < format::MATERIAL_RGB_CHANNELS; ++channel)
        {
            CAPTURE(channel, forward[channel].GetMean(), reversed[channel].GetMean());
            const float64 error = std::sqrt(forward[channel].GetError() * forward[channel].GetError() +
                                            reversed[channel].GetError() * reversed[channel].GetError());
            CHECK(forward[channel].GetMean() > 0);
            CHECK(math::Abs(forward[channel].GetMean() - reversed[channel].GetMean()) <=
                  STANDARD_ERRORS * error + ROUNDING_ALLOWANCE * forward[channel].GetMean());
        }
        // Gold stays coloured under the colourless coat: its red reflectance exceeds its blue near normal incidence.
        if (reciprocity.ViewCosine > 0.8F && reciprocity.LightCosine > 0.8F)
        {
            CHECK(forward[0].GetMean() > forward[2].GetMean());
        }
    }
    // Invalid coats are rejected before evaluation and preserve the output.
    rr::ReferenceBsdf invalid =
        MakeCoatedConductor({ .CoatAlpha = 0.3F, .ConductorAlpha = 0.5F, .CoatEta = 1.5F, .Thickness = 0.01F });
    rr::ReferenceBsdfEvaluation preserved{{1, 2, 3}, 4};
    invalid.Scattering.AlphaU = format::LUDUS_COATING_MIN_ALPHA * 0.5F;
    CHECK(rr::EvaluateReferenceBsdf(invalid, normalWorld, normalWorld, normalWorld, preserved) ==
          rhi::RasterStatus::InvalidDescription);
    invalid.Scattering.AlphaU = 0.3F;
    invalid.Scattering.CoatingEta = 0.9F;
    CHECK(rr::EvaluateReferenceBsdf(invalid, normalWorld, normalWorld, normalWorld, preserved) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(preserved.Value.Z == 3);
    CHECK(preserved.Pdf == 4);
}

TEST_CASE("Smooth dielectrics split by Fresnel reflectance and refract by Snell's law", "[renderer][rt1][dielectric]")
{
    namespace format = ludus::content::scene_format;
    const math::Vector3 normalWorld{0, 0, 1};
    rr::ReferenceBsdf glass;
    glass.Scattering.Model = format::MaterialModel::Dielectric;
    glass.Scattering.Eta = {{1.5F, 1.5F, 1.5F}};
    glass.Scattering.AlphaU = format::MIN_MATERIAL_ALPHA;
    glass.Scattering.AlphaV = format::MIN_MATERIAL_ALPHA;
    // Thanks to Eric Veach, Robust Monte Carlo Methods for Light Transport Simulation (1997),
    // §5.2, https://graphics.stanford.edu/papers/veach_thesis/. Reverse the same Snell pair to expose
    // the camera coefficient in both directions, and keep a unit-throughput importance control.
    struct InterfaceCase final
    {
        bool IsInside;
        float32 Index;
        float32 IncidentSine;
        float32 IncidentCosine;
        float32 TransmittedSine;
        float32 TransmittedCosine;
        float64 Reflectance;
        float64 CameraWeight;
    };
    constexpr float32 AIR_SINE = 0.6F;
    constexpr float32 AIR_COSINE = 0.8F;
    constexpr float32 GLASS_SINE = 0.4F;
    // Snell gives 1 * .6 = 1.5 * .4. Substituting cosines .8 and sqrt(.84) into the
    // two electric-field boundary amplitudes gives the same power reflectance in reverse.
    constexpr float32 GLASS_COSINE = 0.916515139F;
    constexpr float64 PAIR_REFLECTANCE = 0.043894736003448245;
    constexpr float32 GLASS_INDEX = 1.5F;
    constexpr float64 CAMERA_ENTER_WEIGHT = 4.0 / 9.0;
    constexpr float64 CAMERA_EXIT_WEIGHT = 9.0 / 4.0;
    constexpr InterfaceCase CASES[]{
        {false, GLASS_INDEX, AIR_SINE, AIR_COSINE, GLASS_SINE, GLASS_COSINE, PAIR_REFLECTANCE, CAMERA_ENTER_WEIGHT},
        {true, GLASS_INDEX, GLASS_SINE, GLASS_COSINE, AIR_SINE, AIR_COSINE, PAIR_REFLECTANCE, CAMERA_EXIT_WEIGHT},
        {false, 1, AIR_SINE, AIR_COSINE, AIR_SINE, AIR_COSINE, 0, 1},
        {true, GLASS_INDEX, AIR_COSINE, AIR_SINE, 0, 0, 1, 0},
    };
    constexpr float32 PROBABILITY_MARGIN = 2e-6F;
    constexpr float32 DIRECTION_MARGIN = 1e-6F;
    for (const InterfaceCase& fixture : CASES)
    {
        CAPTURE(fixture.IsInside, fixture.Index, fixture.IncidentSine);
        glass.IsViewerInside = fixture.IsInside;
        glass.Scattering.Eta = {{fixture.Index, fixture.Index, fixture.Index}};
        const math::Vector3 viewWorld{fixture.IncidentSine, 0, fixture.IncidentCosine};
        const math::Vector3 reflectionWorld{-fixture.IncidentSine, 0, fixture.IncidentCosine};
        rr::ReferenceBsdfEvaluation evaluated;
        REQUIRE(rr::EvaluateReferenceBsdf(glass, normalWorld, viewWorld, reflectionWorld, evaluated) ==
                rhi::RasterStatus::Ready);
        CHECK(evaluated.Value == math::Vector3{});
        CHECK(evaluated.Pdf == 0);

        const float32 threshold = static_cast<float32>(fixture.Reflectance);
        const float32 lower = math::Max(0.0F, threshold - PROBABILITY_MARGIN);
        const float32 upper = math::Min(1 - PROBABILITY_MARGIN, threshold + PROBABILITY_MARGIN);
        for (const float32 lobeSample : {0.0F, lower, upper, 1 - PROBABILITY_MARGIN})
        {
            CAPTURE(lobeSample);
            rr::ReferenceBsdfSample sampled;
            REQUIRE(rr::SampleReferenceBsdf(glass, normalWorld, viewWorld, {lobeSample, 0.5F, 0.5F}, sampled) ==
                    rhi::RasterStatus::Ready);
            REQUIRE(sampled.Accepted == true);
            CHECK(sampled.IsSpecular == true);
            CHECK(sampled.MisPdf == 0);
            const bool isReflected = lobeSample < threshold;
            if (isReflected == true)
            {
                CHECK(math::Distance(sampled.Direction, reflectionWorld) < DIRECTION_MARGIN);
                CHECK(sampled.Weight == math::Vector3{1, 1, 1});
            }
            else
            {
                CHECK(sampled.Direction.X == Catch::Approx(-fixture.TransmittedSine).margin(DIRECTION_MARGIN));
                CHECK(sampled.Direction.Y == 0);
                CHECK(sampled.Direction.Z == Catch::Approx(-fixture.TransmittedCosine).margin(DIRECTION_MARGIN));
                CHECK(sampled.Weight.X == Catch::Approx(fixture.CameraWeight));
                CHECK(sampled.Weight.Y == sampled.Weight.X);
                CHECK(sampled.Weight.Z == sampled.Weight.X);

                // Wrong-factor light-path control: the importance coefficient is one after lobe selection.
                // With Fresnel restored, misuse still loses 5/9 of transmitted flux entering glass and adds
                // 5/4 leaving it. Multiplying both factors in a slab would conceal both errors.
                const float64 transmittance = 1 - fixture.Reflectance;
                const float64 correctFlux = transmittance;
                const float64 wrongFlux = transmittance * static_cast<float64>(sampled.Weight.X);
                const float64 relativeError = (wrongFlux - correctFlux) / correctFlux;
                CHECK(relativeError == Catch::Approx(fixture.CameraWeight - 1).margin(DIRECTION_MARGIN));
            }
        }
    }
}

TEST_CASE("The tilted diffuse camera evaluation defines a distinct geometric-measure adjoint",
          "[renderer][rt1][adjoint-scattering]")
{
    // Thanks to Eric Veach, Robust Monte Carlo Methods for Light Transport Simulation (1997),
    // §5.3 equations (5.17) and (5.18), https://graphics.stanford.edu/papers/veach_thesis/.
    namespace format = ludus::content::scene_format;
    constexpr math::Vector3 GEOMETRIC_WORLD{0, 0, 1};
    constexpr math::Vector3 TILTED_WORLD{0.6F, 0, 0.8F};
    constexpr math::Vector3 OUTSIDE_WORLD{0.8F, 0, -0.6F};
    constexpr math::Vector3 BELOW_WORLD{1, 0, -0.0001F};
    constexpr math::Vector3 GRAZING_WORLD{1, 0, 0.0001F};
    constexpr float64 ALBEDO = 0.5;
    constexpr float64 TOLERANCE = 1e-7;
    rr::ReferenceBsdf diffuse;
    diffuse.BaseColor = {ALBEDO, ALBEDO, ALBEDO};
    diffuse.Scattering.Model = format::MaterialModel::Diffuse;
    const float64 lambert = ALBEDO / math::kPi;
    for (const math::Vector3 shadingWorld : {GEOMETRIC_WORLD, TILTED_WORLD})
    {
        rr::ReferenceBsdfEvaluation forward;
        rr::ReferenceBsdfEvaluation reverse;
        REQUIRE(rr::EvaluateReferenceBsdf(diffuse, shadingWorld, GEOMETRIC_WORLD, TILTED_WORLD, forward) ==
                rhi::RasterStatus::Ready);
        REQUIRE(rr::EvaluateReferenceBsdf(diffuse, shadingWorld, TILTED_WORLD, GEOMETRIC_WORLD, reverse) ==
                rhi::RasterStatus::Ready);
        CHECK(forward.Value.X == Catch::Approx(lambert));
        CHECK(reverse.Value.X == Catch::Approx(lambert));
        const float64 lightGeometric = static_cast<float64>(TILTED_WORLD.Z);
        const float64 viewGeometric = static_cast<float64>(GEOMETRIC_WORLD.Z);
        const float64 lightShading = static_cast<float64>(math::Dot(shadingWorld, TILTED_WORLD));
        const float64 viewShading = static_cast<float64>(shadingWorld.Z);
        CHECK(forward.Pdf == Catch::Approx(lightShading / math::kPi));

        const float64 radiance = static_cast<float64>(forward.Value.X) * lightShading / lightGeometric;
        const float64 swappedImportance = lambert * lightShading / lightGeometric;
        const float64 importance = lambert * viewShading / viewGeometric;
        CHECK(radiance == Catch::Approx(swappedImportance).margin(TOLERANCE));
        CHECK(static_cast<float64>(reverse.Value.X) * viewShading / viewGeometric ==
              Catch::Approx(importance).margin(TOLERANCE));
        const float64 wrongRatio = shadingWorld == GEOMETRIC_WORLD ? 1.0 : 25.0 / 16.0;
        CHECK(radiance / importance == Catch::Approx(wrongRatio));
    }

    const auto evaluateProjectedCamera = [&](math::Vector3 lightWorld) {
        if (lightWorld.Z <= 0)
        {
            return 0.0;
        }
        rr::ReferenceBsdfEvaluation evaluation;
        REQUIRE(rr::EvaluateReferenceBsdf(diffuse, TILTED_WORLD, GEOMETRIC_WORLD, lightWorld, evaluation) ==
                rhi::RasterStatus::Ready);
        return static_cast<float64>(evaluation.Value.X) * static_cast<float64>(math::Dot(TILTED_WORLD, lightWorld));
    };
    // The hemisphere gate precedes the ratio. Use the already projected coefficient on the
    // admitted side: the raw f_R grows like 1/g, while f_R*g tends to (albedo/pi)*0.6.
    CHECK(math::Dot(TILTED_WORLD, BELOW_WORLD) > 0);
    CHECK(evaluateProjectedCamera(OUTSIDE_WORLD) == 0);
    CHECK(evaluateProjectedCamera(BELOW_WORLD) == 0);
    CHECK(evaluateProjectedCamera({1, 0, 0}) == 0);
    constexpr float64 LIMIT_MARGIN = 2e-5;
    CHECK(evaluateProjectedCamera(GRAZING_WORLD) ==
          Catch::Approx(lambert * static_cast<float64>(TILTED_WORLD.X)).margin(LIMIT_MARGIN));
}

TEST_CASE("Thin dielectrics sum their interreflections and pass light undeviated", "[renderer][rt1][dielectric]")
{
    namespace format = ludus::content::scene_format;
    const math::Vector3 normalWorld{0, 0, 1};
    rr::ReferenceBsdf pane;
    pane.Scattering.Model = format::MaterialModel::ThinDielectric;
    pane.Scattering.Eta = {{1.5F, 1.5F, 1.5F}};
    pane.Scattering.AlphaU = format::MIN_MATERIAL_ALPHA;
    pane.Scattering.AlphaV = format::MIN_MATERIAL_ALPHA;
    // At normal incidence R = 0.04 and the slab reflects R + T^2 R / (1 - R^2) = 2R / (1 + R).
    const float32 slabReflectance = 2 * 0.04F / 1.04F;
    for (const bool isViewerInside : {false, true})
    {
        pane.IsViewerInside = isViewerInside; // A thin slab is symmetric.
        rr::ReferenceBsdfSample reflected;
        REQUIRE(rr::SampleReferenceBsdf(pane, normalWorld, normalWorld, {slabReflectance * 0.99F, 0, 0}, reflected) ==
                rhi::RasterStatus::Ready);
        CHECK(reflected.Direction.Z == Catch::Approx(1));
        rr::ReferenceBsdfSample transmitted;
        REQUIRE(rr::SampleReferenceBsdf(pane, normalWorld, normalWorld, {slabReflectance * 1.01F, 0, 0}, transmitted) ==
                rhi::RasterStatus::Ready);
        CHECK(transmitted.Direction.Z == Catch::Approx(-1));
        CHECK(transmitted.Weight == math::Vector3{1, 1, 1});
    }
    const math::Vector3 viewWorld{0.6F, 0, 0.8F};
    rr::ReferenceBsdfSample straight;
    REQUIRE(rr::SampleReferenceBsdf(pane, normalWorld, viewWorld, {0.999F, 0, 0}, straight) ==
            rhi::RasterStatus::Ready);
    CHECK(straight.Direction == -viewWorld);
}

TEST_CASE("Rough solid glass samples visible facets on both sides", "[renderer][rt1][dielectric]")
{
    namespace format = ludus::content::scene_format;
    const math::Vector3 normalWorld{0, 0, 1};
    rr::ReferenceBsdf glass;
    glass.Scattering = format::MakeDielectricScattering(format::MaterialModel::Dielectric, { .IndexD = 1.5F });
    glass.Scattering.AlphaU = 0.3F;
    glass.Scattering.AlphaV = 0.3F;
    rr::ReferenceBsdfSample sampled;
    for (const bool isInside : {false, true})
    {
        glass.IsViewerInside = isInside;
        // A disk centre draw selects the macro normal. Masking is one and the eta scale remains.
        REQUIRE(rr::SampleReferenceBsdf(glass, normalWorld, normalWorld, {0.5F, 0, 0}, sampled) ==
                rhi::RasterStatus::Ready);
        REQUIRE(sampled.Accepted == true);
        CHECK(sampled.Direction.Z == Catch::Approx(-1));
        CHECK(sampled.Weight.X == Catch::Approx(isInside == true ? 2.25F : 1 / 2.25F));
        REQUIRE(rr::SampleReferenceBsdf(glass, normalWorld, normalWorld, {0, 0.5F, 0}, sampled) ==
                rhi::RasterStatus::Ready);
        REQUIRE(sampled.Accepted == true);
        // Normal incidence and a half-radius-squared disk sample give a microfacet slope of alpha.
        CHECK(sampled.Direction.Z == Catch::Approx((1 - 0.09F) / (1 + 0.09F)));
        CHECK(sampled.Weight.X > 0);
        CHECK(sampled.Weight.X < 1);
        REQUIRE(rr::SampleReferenceBsdf(glass, normalWorld, normalWorld, {0, 0.99F, 0}, sampled) ==
                rhi::RasterStatus::Ready);
        CHECK(sampled.Accepted == false);
    }
    // At normal incidence a GGX slope r has CDF r^2 / (alpha^2 + r^2).
    // An inside ray crosses the critical angle at r^2 = 1 / (eta^2 - 1).
    // On either side of that threshold the reflected direction remains above the surface.
    const float32 criticalDraw = 1 / (1 + 0.3F * 0.3F * (1.5F * 1.5F - 1));
    REQUIRE(rr::SampleReferenceBsdf(glass, normalWorld, normalWorld, {0.999F, criticalDraw - 0.001F, 0}, sampled) ==
            rhi::RasterStatus::Ready);
    REQUIRE(sampled.Accepted == true);
    CHECK(sampled.Direction.Z < 0);
    REQUIRE(rr::SampleReferenceBsdf(glass, normalWorld, normalWorld, {0.999F, criticalDraw + 0.001F, 0}, sampled) ==
            rhi::RasterStatus::Ready);
    REQUIRE(sampled.Accepted == true);
    CHECK(sampled.Direction.Z > 0);
    glass.Scattering.Eta = {{1, 1, 1}};
    const math::Vector3 viewWorld{0.96F, 0, 0.28F};
    REQUIRE(rr::SampleReferenceBsdf(glass, normalWorld, viewWorld, {0.5F, 0.8F, 0.2F}, sampled) ==
            rhi::RasterStatus::Ready);
    REQUIRE(sampled.Accepted == true);
    CHECK(sampled.Direction.Z == Catch::Approx(-viewWorld.Z));
    CHECK(sampled.Weight.X == 1);
    glass.Scattering.Model = format::MaterialModel::ThinDielectric;
    CHECK(rr::SampleReferenceBsdf(glass, normalWorld, normalWorld, {0, 0, 0}, sampled) ==
          rhi::RasterStatus::InvalidDescription);
}

TEST_CASE("Reference dielectrics admit one real index and isotropic solid glass", "[renderer][rt1][dielectric]")
{
    namespace format = ludus::content::scene_format;
    const math::Vector3 normalWorld{0, 0, 1};
    rr::ReferenceBsdf glass;
    glass.Scattering.Model = format::MaterialModel::Dielectric;
    glass.Scattering.Eta = {{1.5F, 1.5F, 1.5F}};
    glass.Scattering.AlphaU = format::MIN_MATERIAL_ALPHA;
    glass.Scattering.AlphaV = format::MIN_MATERIAL_ALPHA;
    rr::ReferenceBsdfSample sampled;
    REQUIRE(rr::SampleReferenceBsdf(glass, normalWorld, normalWorld, {0.5F, 0, 0}, sampled) ==
            rhi::RasterStatus::Ready);
    const rr::ReferenceBsdfSample previous = sampled;
    // Channel-wise indices are not a declared dispersion; K[1..2] would be absorption, and K[0] is an Abbe number.
    rr::ReferenceBsdf unequalChannels = glass;
    unequalChannels.Scattering.Eta[2] = 1.52F;
    rr::ReferenceBsdf absorbing = glass;
    absorbing.Scattering.K[1] = 0.1F;
    rr::ReferenceBsdf belowAbbeRange = glass;
    belowAbbeRange.Scattering.K[0] = format::MIN_DIELECTRIC_ABBE_NUMBER * 0.5F;
    rr::ReferenceBsdf rough = glass;
    rough.Scattering.AlphaU = format::LUDUS_SMOOTH_INTERFACE_ALPHA;
    // Unequal widths are outside the isotropic profile.
    rough.Scattering.AlphaV = format::MIN_MATERIAL_ALPHA;
    for (const rr::ReferenceBsdf& rejected : {unequalChannels, absorbing, belowAbbeRange, rough})
    {
        CHECK(rr::SampleReferenceBsdf(rejected, normalWorld, normalWorld, {0.9F, 0, 0}, sampled) ==
              rhi::RasterStatus::InvalidDescription);
        CHECK(sampled.Direction == previous.Direction);
    }
    // An index-matched interface never reflects.
    glass.Scattering.Eta = {{1, 1, 1}};
    REQUIRE(rr::SampleReferenceBsdf(glass, normalWorld, {0.6F, 0, 0.8F}, {0, 0, 0}, sampled) ==
            rhi::RasterStatus::Ready);
    CHECK(sampled.Direction.X == Catch::Approx(-0.6F));
    CHECK(sampled.Direction.Z == Catch::Approx(-0.8F));
}

TEST_CASE("A dispersive dielectric refracts each wavelength by Snell's law at its own index",
          "[renderer][rt1][dielectric][dispersion]")
{
    namespace format = ludus::content::scene_format;
    const math::Vector3 normalWorld{0, 0, 1};
    // pbrt-v4's glass-F11 as the importers declare it.
    constexpr format::DielectricDispersion FLINT{ .IndexD = 1.784743F, .AbbeNumber = 25.7F };
    rr::ReferenceBsdf glass;
    glass.Scattering = format::MakeDielectricScattering(format::MaterialModel::Dielectric, FLINT);
    const float32 incidentSine = 0.6F;
    const math::Vector3 viewWorld{incidentSine, 0, 0.8F};
    // The index of each wavelength in float64 from the Cauchy coefficients that n_d and V_d determine, solved here
    // from n_F - n_C = (n_d - 1) / V_d instead of evaluated through ComputeDielectricIndex. Zero is RGB transport.
    const float64 lineF = static_cast<float64>(format::LUDUS_DIELECTRIC_F_LINE_NANOMETERS);
    const float64 lineD = static_cast<float64>(format::LUDUS_DIELECTRIC_D_LINE_NANOMETERS);
    const float64 lineC = static_cast<float64>(format::LUDUS_DIELECTRIC_C_LINE_NANOMETERS);
    const float64 indexD = static_cast<float64>(FLINT.IndexD);
    const float64 cauchyB =
        (indexD - 1) / static_cast<float64>(FLINT.AbbeNumber) / (1 / (lineF * lineF) - 1 / (lineC * lineC));
    const float64 cauchyA = indexD - cauchyB / (lineD * lineD);
    float64 previousSine = 0;
    for (const float32 wavelength : {0.0F, 780.0F, 656.2725F, 587.5618F, 486.1327F, 380.0F})
    {
        CAPTURE(wavelength);
        glass.WavelengthNanometers = wavelength;
        const float64 lambda = static_cast<float64>(wavelength);
        const float64 eta = wavelength == 0 ? indexD : cauchyA + cauchyB / (lambda * lambda);
        rr::ReferenceBsdfSample transmitted;
        // 0.999 exceeds every Fresnel reflectance at this incidence, so each sample refracts.
        REQUIRE(rr::SampleReferenceBsdf(glass, normalWorld, viewWorld, {0.999F, 0.5F, 0.5F}, transmitted) ==
                rhi::RasterStatus::Ready);
        REQUIRE(transmitted.Accepted == true);
        const float64 transmittedSine = static_cast<float64>(incidentSine) / eta;
        CHECK(transmitted.Direction.X == Catch::Approx(-transmittedSine).margin(1e-6));
        CHECK(transmitted.Direction.Z ==
              Catch::Approx(-math::Sqrt(1 - transmittedSine * transmittedSine)).margin(1e-6));
        CHECK(transmitted.Weight.Y == Catch::Approx(1 / (eta * eta)).epsilon(1e-5));
        // Normal dispersion: shorter wavelengths bend more, toward the normal.
        if (wavelength > 0)
        {
            const float64 sine = static_cast<float64>(-transmitted.Direction.X);
            CHECK((previousSine == 0 || sine < previousSine) == true);
            previousSine = sine;
        }
    }
    // RGB transport at zero wavelength and the d line both refract at n_d.
    rr::ReferenceBsdfSample atRgb;
    rr::ReferenceBsdfSample atLineD;
    glass.WavelengthNanometers = 0;
    REQUIRE(rr::SampleReferenceBsdf(glass, normalWorld, viewWorld, {0.999F, 0.5F, 0.5F}, atRgb) ==
            rhi::RasterStatus::Ready);
    glass.WavelengthNanometers = format::LUDUS_DIELECTRIC_D_LINE_NANOMETERS;
    REQUIRE(rr::SampleReferenceBsdf(glass, normalWorld, viewWorld, {0.999F, 0.5F, 0.5F}, atLineD) ==
            rhi::RasterStatus::Ready);
    CHECK(atRgb.Direction.X == Catch::Approx(atLineD.Direction.X).margin(1e-6));
    // A nondispersive index ignores the wavelength.
    rr::ReferenceBsdf plain = glass;
    plain.Scattering.K[0] = 0;
    rr::ReferenceBsdfSample atBlue;
    plain.WavelengthNanometers = 400;
    REQUIRE(rr::SampleReferenceBsdf(plain, normalWorld, viewWorld, {0.999F, 0.5F, 0.5F}, atBlue) ==
            rhi::RasterStatus::Ready);
    plain.WavelengthNanometers = 0;
    rr::ReferenceBsdfSample atNone;
    REQUIRE(rr::SampleReferenceBsdf(plain, normalWorld, viewWorld, {0.999F, 0.5F, 0.5F}, atNone) ==
            rhi::RasterStatus::Ready);
    CHECK(atBlue.Direction == atNone.Direction);
}

TEST_CASE("Diffuse conductor Mix samples the full weighted directional density", "[renderer][rt1][materials][mix]")
{
    namespace format = ludus::content::scene_format;
    const math::Vector3 normalWorld{0, 0, 1};
    rr::ReferenceBsdf conductor;
    conductor.Scattering.Model = format::MaterialModel::Conductor;
    conductor.Scattering.AlphaU = 0.3F;
    conductor.Scattering.AlphaV = conductor.Scattering.AlphaU;
    conductor.Scattering.Eta = {{0.7F, 0.8F, 0.9F}};
    conductor.Scattering.K = {{3, 4, 5}};
    rr::ReferenceBsdf diffuse = conductor;
    diffuse.BaseColor = {0.2F, 0.4F, 0.8F};
    diffuse.Scattering.Model = format::MaterialModel::Diffuse;
    rr::ReferenceBsdf mixed = conductor;
    mixed.BaseColor = diffuse.BaseColor;
    mixed.Scattering.Model = format::MaterialModel::DiffuseConductorMix;
    for (const float32 weight : {0.0F, 0.25F, 1.0F})
    {
        mixed.Metallic = weight;
        for (const float32 selector : {0.125F, 0.625F})
        {
            const math::Vector3 random{selector, 0.2F, 0.7F};
            const rr::ReferenceBsdf& selected = selector < weight ? conductor : diffuse;
            rr::ReferenceBsdfSample lobe;
            rr::ReferenceBsdfSample sample;
            REQUIRE(rr::SampleReferenceBsdf(selected, normalWorld, normalWorld, random, lobe) ==
                    rhi::RasterStatus::Ready);
            REQUIRE(rr::SampleReferenceBsdf(mixed, normalWorld, normalWorld, random, sample) ==
                    rhi::RasterStatus::Ready);
            REQUIRE(lobe.Accepted == true);
            REQUIRE(sample.Accepted == true);
            CHECK(sample.Direction == lobe.Direction);
            rr::ReferenceBsdfEvaluation matte;
            rr::ReferenceBsdfEvaluation metal;
            REQUIRE(rr::EvaluateReferenceBsdf(diffuse, normalWorld, normalWorld, sample.Direction, matte) ==
                    rhi::RasterStatus::Ready);
            REQUIRE(rr::EvaluateReferenceBsdf(conductor, normalWorld, normalWorld, sample.Direction, metal) ==
                    rhi::RasterStatus::Ready);
            const float32 density = (1 - weight) * matte.Pdf + weight * metal.Pdf;
            const math::Vector3 value = matte.Value * (1 - weight) + metal.Value * weight;
            CHECK(sample.MisPdf == Catch::Approx(density));
            CHECK(math::Distance(sample.Evaluation.Value, value) < 1e-6F);
            CHECK(math::Distance(sample.Weight, value * (sample.Direction.Z / density)) < 1e-6F);
        }
    }
}

TEST_CASE("Project BRDF samples the authored powers and full mixture density",
          "[renderer][rt1][materials][project-brdf]")
{
    namespace format = ludus::content::scene_format;
    const math::Vector3 normalWorld{0, 0, 1};
    const math::Vector3 viewWorld{0.6F, 0, 0.8F};
    rr::ReferenceBsdf material;
    material.Scattering.Model = format::MaterialModel::ProjectBrdf;
    material.Scattering.Eta = {{0.25F, 0, 0.75F}};
    material.Scattering.K = {{0, 12, 4}};
    material.Scattering.CoatingThickness = 1;
    material.BaseColor = {0.2F, 0.4F, 0.8F};
    material.Roughness = 0.5F;
    for (const float32 selector : {0.125F, 0.625F})
    {
        rr::ReferenceBsdfSample sample;
        REQUIRE(rr::SampleReferenceBsdf(material, normalWorld, viewWorld, {selector, 0.75F, 0.125F}, sample) ==
                rhi::RasterStatus::Ready);
        REQUIRE(sample.Accepted == true);
        const float32 cosine = selector < 0.25F ? 0.5F : math::Sqrt(0.5F);
        const float32 expectedPdf = (0.25F * cosine + 1.5F * cosine * cosine * cosine) / math::kPiF;
        const float32 expectedValue = (0.25F + 1.5F * cosine * cosine * viewWorld.Z * viewWorld.Z) / math::kPiF;
        CHECK(sample.Direction.Z == Catch::Approx(cosine));
        CHECK(sample.MisPdf == Catch::Approx(expectedPdf));
        CHECK(math::Distance(sample.Evaluation.Value, material.BaseColor * expectedValue) < 1e-6F);
        CHECK(math::Distance(sample.Weight, material.BaseColor * (expectedValue * cosine / expectedPdf)) < 1e-6F);
        rr::ReferenceBsdfEvaluation reversed;
        REQUIRE(rr::EvaluateReferenceBsdf(material, normalWorld, sample.Direction, viewWorld, reversed) ==
                rhi::RasterStatus::Ready);
        CHECK(math::Distance(reversed.Value, sample.Evaluation.Value) < 1e-6F);
    }
}

namespace
{
namespace program_format = ludus::content::scene_format;
using program_format::MaterialLobeOperation;
using program_format::MaterialProgram;
using program_format::MaterialProgramInput;
using program_format::MaterialProgramOpcode;

/// Append one instruction writing register destination.
void AddInstruction(MaterialProgram& inoutProgram,
                    MaterialProgramOpcode opcode,
                    uint8 destination,
                    uint8 operandA,
                    uint8 operandB = 0,
                    uint8 operandC = 0)
{
    inoutProgram.Instructions[inoutProgram.InstructionCount] =
    {
        .Opcode = opcode,
        .Destination = destination,
        .OperandA = operandA,
        .OperandB = operandB,
        .OperandC = operandC,
    };
    ++inoutProgram.InstructionCount;
}
/// Load an RGB constant into register destination.
void AddConstant(MaterialProgram& inoutProgram, uint8 destination, math::Vector3 value)
{
    inoutProgram.Constants[inoutProgram.ConstantCount] = {{value.X, value.Y, value.Z, 0}};
    AddInstruction(inoutProgram,
                   MaterialProgramOpcode::Constant,
                   destination,
                   static_cast<uint8>(inoutProgram.ConstantCount));
    ++inoutProgram.ConstantCount;
}
void AddLobe(MaterialProgram& inoutProgram, program_format::MaterialProgramLobe lobe)
{
    inoutProgram.Lobes[inoutProgram.LobeCount] = lobe;
    ++inoutProgram.LobeCount;
}
/// The built-in Mix as a program: diffuse weighted by (1 - metallic) * base colour, and a conductor
/// weighted by metallic with roughness 0.5, so alpha 0.25.
MaterialProgram MakeMixProgram(math::Vector3 eta, math::Vector3 k)
{
    MaterialProgram program;
    AddInstruction(program, MaterialProgramOpcode::SurfaceInput, 0, static_cast<uint8>(MaterialProgramInput::Metallic));
    AddInstruction(program, MaterialProgramOpcode::OneMinus, 1, 0);
    AddInstruction(program,
                   MaterialProgramOpcode::SurfaceInput,
                   2,
                   static_cast<uint8>(MaterialProgramInput::BaseColor));
    AddInstruction(program, MaterialProgramOpcode::Multiply, 3, 1, 2);
    AddConstant(program, 4, {0.5F, 0.5F, 0.5F});
    AddLobe(program,
            {
                .Operation = MaterialLobeOperation::Diffuse,
                .WeightRegister = 3,
                .RoughnessRegister = program_format::NO_MATERIAL_PROGRAM_REGISTER,
            });
    AddLobe(program,
            {
                .Operation = MaterialLobeOperation::Conductor,
                .WeightRegister = 0,
                .RoughnessRegister = 4,
                .Eta = {{eta.X, eta.Y, eta.Z}},
                .K = {{k.X, k.Y, k.Z}},
            });
    return program;
}
/// Directions over the upper hemisphere, including grazing ones.
math::Vector3 MakeHemisphereDirection(float32 cosine, float32 azimuth)
{
    const float32 sine = math::Sqrt(1 - cosine * cosine);
    return {sine * math::Cos(azimuth), sine * math::Sin(azimuth), cosine};
}
} // namespace

TEST_CASE("Closure programs reproduce the built-in Mix and project BRDF", "[renderer][rt1][materials][program]")
{
    const math::Vector3 normalWorld{0, 0, 1};
    const math::Vector3 eta{0.7F, 0.8F, 0.9F};
    const math::Vector3 k{3, 4, 5};
    const MaterialProgram mixProgram = MakeMixProgram(eta, k);
    REQUIRE(program_format::IsMaterialProgramValid(mixProgram) == true);
    rr::ReferenceBsdf mixed;
    mixed.Scattering.Model = program_format::MaterialModel::DiffuseConductorMix;
    mixed.Scattering.AlphaU = 0.25F;
    mixed.Scattering.AlphaV = 0.25F;
    mixed.Scattering.Eta = {{eta.X, eta.Y, eta.Z}};
    mixed.Scattering.K = {{k.X, k.Y, k.Z}};
    mixed.Metallic = 0.4F;
    rr::ReferenceBsdf lowered = mixed;
    lowered.Scattering = {};
    lowered.Scattering.Model = program_format::MaterialModel::Program;
    lowered.ProgramOrNull = &mixProgram;
    // Selection uses the mean weight, which equals the Mix's conductor probability for a white base,
    // so value and density both match; a tinted base keeps the value but samples differently.
    for (const math::Vector3 baseColor : {math::Vector3{1, 1, 1}, math::Vector3{0.2F, 0.4F, 0.8F}})
    {
        mixed.BaseColor = baseColor;
        lowered.BaseColor = baseColor;
        const bool isWhite = baseColor.X == 1;
        for (const float32 viewCosine : {0.95F, 0.4F, 0.05F})
        {
            const math::Vector3 viewWorld = MakeHemisphereDirection(viewCosine, 0.3F);
            for (const float32 lightCosine : {0.9F, 0.5F, 0.1F})
            {
                for (const float32 azimuth : {0.0F, 1.5F, 3.0F})
                {
                    const math::Vector3 lightWorld = MakeHemisphereDirection(lightCosine, azimuth);
                    rr::ReferenceBsdfEvaluation expected;
                    rr::ReferenceBsdfEvaluation actual;
                    REQUIRE(rr::EvaluateReferenceBsdf(mixed, normalWorld, viewWorld, lightWorld, expected) ==
                            rhi::RasterStatus::Ready);
                    REQUIRE(rr::EvaluateReferenceBsdf(lowered, normalWorld, viewWorld, lightWorld, actual) ==
                            rhi::RasterStatus::Ready);
                    CHECK(actual.Value.X == Catch::Approx(expected.Value.X).epsilon(1e-5));
                    CHECK(actual.Value.Y == Catch::Approx(expected.Value.Y).epsilon(1e-5));
                    CHECK(actual.Value.Z == Catch::Approx(expected.Value.Z).epsilon(1e-5));
                    if (isWhite == true)
                    {
                        CHECK(actual.Pdf == Catch::Approx(expected.Pdf).epsilon(1e-5));
                    }
                }
            }
        }
    }

    // A two-lobe project BRDF: weights 0.25 and 0.75 of the base colour, powers 12 and 4.
    MaterialProgram brdfProgram;
    AddInstruction(brdfProgram,
                   MaterialProgramOpcode::SurfaceInput,
                   0,
                   static_cast<uint8>(MaterialProgramInput::BaseColor));
    AddConstant(brdfProgram, 1, {0.25F, 0.25F, 0.25F});
    AddConstant(brdfProgram, 2, {0.75F, 0.75F, 0.75F});
    AddInstruction(brdfProgram, MaterialProgramOpcode::Multiply, 3, 0, 1);
    AddInstruction(brdfProgram, MaterialProgramOpcode::Multiply, 4, 0, 2);
    AddInstruction(brdfProgram,
                   MaterialProgramOpcode::SurfaceInput,
                   5,
                   static_cast<uint8>(MaterialProgramInput::Roughness));
    AddLobe(brdfProgram,
            {
                .Operation = MaterialLobeOperation::CosinePower,
                .WeightRegister = 3,
                .RoughnessRegister = 5,
                .Power = 12,
            });
    AddLobe(brdfProgram,
            {
                .Operation = MaterialLobeOperation::CosinePower,
                .WeightRegister = 4,
                .RoughnessRegister = 5,
                .Power = 4,
            });
    REQUIRE(program_format::IsMaterialProgramValid(brdfProgram) == true);
    rr::ReferenceBsdf brdf;
    brdf.Scattering.Model = program_format::MaterialModel::ProjectBrdf;
    brdf.Scattering.Eta = {{0.25F, 0.75F, 0}};
    brdf.Scattering.K = {{12, 4, 0}};
    brdf.Scattering.CoatingThickness = 1;
    brdf.BaseColor = {0.2F, 0.4F, 0.8F};
    brdf.Roughness = 0.3F;
    rr::ReferenceBsdf brdfLowered = brdf;
    brdfLowered.Scattering = {};
    brdfLowered.Scattering.Model = program_format::MaterialModel::Program;
    brdfLowered.ProgramOrNull = &brdfProgram;
    for (const float32 viewCosine : {0.95F, 0.4F})
    {
        const math::Vector3 viewWorld = MakeHemisphereDirection(viewCosine, 0.3F);
        for (const float32 lightCosine : {0.9F, 0.5F, 0.1F})
        {
            const math::Vector3 lightWorld = MakeHemisphereDirection(lightCosine, 2.0F);
            rr::ReferenceBsdfEvaluation expected;
            rr::ReferenceBsdfEvaluation actual;
            REQUIRE(rr::EvaluateReferenceBsdf(brdf, normalWorld, viewWorld, lightWorld, expected) ==
                    rhi::RasterStatus::Ready);
            REQUIRE(rr::EvaluateReferenceBsdf(brdfLowered, normalWorld, viewWorld, lightWorld, actual) ==
                    rhi::RasterStatus::Ready);
            CHECK(math::Distance(actual.Value, expected.Value) < 1e-5F * (1 + math::Length(expected.Value)));
            CHECK(actual.Pdf == Catch::Approx(expected.Pdf).epsilon(1e-5));
        }
    }
}

TEST_CASE("Closure-program sampling matches its density, energy and reciprocity", "[renderer][rt1][materials][program]")
{
    // Diffuse, conductor and cosine-power lobes whose weights come from the surface inputs.
    MaterialProgram program = MakeMixProgram({0.2F, 0.9F, 1.1F}, {3.9F, 2.4F, 2.2F});
    AddInstruction(program, MaterialProgramOpcode::Clamp, 5, 1);
    AddConstant(program, 6, {0.3F, 0.2F, 0.1F});
    AddInstruction(program, MaterialProgramOpcode::Lerp, 7, 6, 5, 0);
    AddLobe(program,
            {
                .Operation = MaterialLobeOperation::CosinePower,
                .WeightRegister = 7,
                .RoughnessRegister = 4,
                .Power = 16,
            });
    REQUIRE(program_format::IsMaterialProgramValid(program) == true);
    rr::ReferenceBsdf material;
    material.Scattering.Model = program_format::MaterialModel::Program;
    material.ProgramOrNull = &program;
    material.BaseColor = {0.6F, 0.3F, 0.1F};
    material.Metallic = 0.35F;
    material.Roughness = 0.4F;
    constexpr usize SIDE = 96;
    const math::Vector3 normalWorld{0, 0, 1};
    for (const float32 viewCosine : {1.0F, 0.3F})
    {
        const math::Vector3 viewWorld = MakeHemisphereDirection(viewCosine, 0);
        float64 densityIntegral = 0;
        float64 energyIntegral = 0;
        float64 sampledEnergy = 0;
        usize accepted = 0;
        for (usize y = 0; y < SIDE; ++y)
        {
            const float32 cosine = (static_cast<float32>(y) + 0.5F) / static_cast<float32>(SIDE);
            for (usize x = 0; x < SIDE; ++x)
            {
                const float32 azimuthSample = (static_cast<float32>(x) + 0.5F) / static_cast<float32>(SIDE);
                const math::Vector3 lightWorld = MakeHemisphereDirection(cosine, math::kTauF * azimuthSample);
                rr::ReferenceBsdfEvaluation evaluated;
                REQUIRE(rr::EvaluateReferenceBsdf(material, normalWorld, viewWorld, lightWorld, evaluated) ==
                        rhi::RasterStatus::Ready);
                densityIntegral += static_cast<float64>(evaluated.Pdf) * math::kTau;
                energyIntegral += static_cast<float64>(evaluated.Value.X * cosine) * math::kTau;
                rr::ReferenceBsdfEvaluation reversed;
                REQUIRE(rr::EvaluateReferenceBsdf(material, normalWorld, lightWorld, viewWorld, reversed) ==
                        rhi::RasterStatus::Ready);
                CHECK(math::Distance(reversed.Value, evaluated.Value) <= 1e-5F * (1 + math::Length(evaluated.Value)));
                // A lattice offset decorrelates the lobe selector from both direction values.
                constexpr usize SELECTOR_X_STRIDE = 37;
                constexpr usize SELECTOR_Y_STRIDE = 11;
                const float32 selector =
                    (static_cast<float32>((x * SELECTOR_X_STRIDE + y * SELECTOR_Y_STRIDE) % SIDE) + 0.5F) /
                    static_cast<float32>(SIDE);
                rr::ReferenceBsdfSample sampled;
                REQUIRE(rr::SampleReferenceBsdf(material,
                                                normalWorld,
                                                viewWorld,
                                                {selector, cosine, azimuthSample},
                                                sampled) == rhi::RasterStatus::Ready);
                if (sampled.Accepted == true)
                {
                    ++accepted;
                    rr::ReferenceBsdfEvaluation matched;
                    REQUIRE(rr::EvaluateReferenceBsdf(material, normalWorld, viewWorld, sampled.Direction, matched) ==
                            rhi::RasterStatus::Ready);
                    CHECK(matched.Pdf == sampled.Evaluation.Pdf);
                    CHECK(sampled.MisPdf == matched.Pdf);
                    sampledEnergy += static_cast<float64>(sampled.Weight.X);
                }
            }
        }
        const float64 sampleCount = static_cast<float64>(SIDE * SIDE);
        // The density integrates to the accepted fraction; the conductor's null proposals keep their mass.
        CHECK(math::Abs(densityIntegral / sampleCount - static_cast<float64>(accepted) / sampleCount) < 0.01);
        CHECK(math::Abs(energyIntegral / sampleCount - sampledEnergy / sampleCount) < 0.02);
    }
}

TEST_CASE("A grain mask weights two distinct lobes by itself and its complement", "[renderer][rt1][materials][program]")
{
    namespace fixtures = ludus::renderer_tests;
    const MaterialProgram program = fixtures::MakeGrainMixProgram();
    REQUIRE(program_format::IsMaterialProgramValid(program) == true);
    rr::ReferenceBsdf grain;
    grain.Scattering.Model = program_format::MaterialModel::Program;
    grain.ProgramOrNull = &program;
    grain.Roughness = fixtures::GRAIN_MIX_ROUGHNESS;
    CHECK(program_format::SupportsFixedDimensionReflection(grain.Scattering, program) == true);
    // The two lobes evaluated independently as typed models: a white Lambertian and the glossy gold conductor.
    rr::ReferenceBsdf diffuse;
    diffuse.Scattering.Model = program_format::MaterialModel::Diffuse;
    rr::ReferenceBsdf conductor;
    conductor.Scattering.Model = program_format::MaterialModel::Conductor;
    conductor.Scattering.AlphaU = fixtures::GRAIN_MIX_ROUGHNESS * fixtures::GRAIN_MIX_ROUGHNESS;
    conductor.Scattering.AlphaV = conductor.Scattering.AlphaU;
    conductor.Scattering.Eta = fixtures::GOLD_ETA;
    conductor.Scattering.K = fixtures::GOLD_K;
    const math::Vector3 normalWorld{0, 0, 1};
    const math::Vector3 viewWorld = MakeHemisphereDirection(0.8F, 0);
    // The mirror direction, where the gold peaks, and two off-specular directions.
    constexpr usize LIGHT_COUNT = 3;
    const StaticArray<math::Vector3, LIGHT_COUNT> lightsWorld{{
        {-viewWorld.X, -viewWorld.Y, viewWorld.Z},
        MakeHemisphereDirection(0.5F, 2.0F),
        MakeHemisphereDirection(0.95F, 1.0F),
    }};
    constexpr float32 INTERIOR_MASK = 0.35F;
    constexpr float32 RELATIVE_TOLERANCE = 1e-5F;
    for (const float32 mask : {0.0F, 1.0F, INTERIOR_MASK})
    {
        CAPTURE(mask);
        grain.BaseColor = {mask, mask, mask};
        for (const math::Vector3& lightWorld : lightsWorld)
        {
            CAPTURE(lightWorld.X, lightWorld.Y, lightWorld.Z);
            rr::ReferenceBsdfEvaluation mixed;
            rr::ReferenceBsdfEvaluation matte;
            rr::ReferenceBsdfEvaluation gold;
            REQUIRE(rr::EvaluateReferenceBsdf(grain, normalWorld, viewWorld, lightWorld, mixed) ==
                    rhi::RasterStatus::Ready);
            REQUIRE(rr::EvaluateReferenceBsdf(diffuse, normalWorld, viewWorld, lightWorld, matte) ==
                    rhi::RasterStatus::Ready);
            REQUIRE(rr::EvaluateReferenceBsdf(conductor, normalWorld, viewWorld, lightWorld, gold) ==
                    rhi::RasterStatus::Ready);
            // The selection weights are the weights' means, 1 - m and m, so they already sum to one.
            const math::Vector3 value = matte.Value * (1 - mask) + gold.Value * mask;
            const float32 density = matte.Pdf * (1 - mask) + gold.Pdf * mask;
            CHECK(math::Distance(mixed.Value, value) <= RELATIVE_TOLERANCE * (1 + math::Length(value)));
            CHECK(mixed.Pdf == Catch::Approx(density).epsilon(RELATIVE_TOLERANCE));
        }
        // Continuation proposes from the full mixture: each sample's density and weight are the mixture's at the
        // sampled direction, and the sampled albedo is the weighted sum of the lobes' sampled albedos.
        constexpr usize SIDE = 64;
        float64 mixedAlbedo = 0;
        float64 matteAlbedo = 0;
        float64 goldAlbedo = 0;
        for (usize y = 0; y < SIDE; ++y)
        {
            for (usize x = 0; x < SIDE; ++x)
            {
                const float32 first = (static_cast<float32>(x) + 0.5F) / static_cast<float32>(SIDE);
                const float32 second = (static_cast<float32>(y) + 0.5F) / static_cast<float32>(SIDE);
                // A lattice offset decorrelates the lobe selector from both direction values.
                constexpr usize SELECTOR_X_STRIDE = 37;
                constexpr usize SELECTOR_Y_STRIDE = 11;
                const float32 selector =
                    (static_cast<float32>((x * SELECTOR_X_STRIDE + y * SELECTOR_Y_STRIDE) % SIDE) + 0.5F) /
                    static_cast<float32>(SIDE);
                rr::ReferenceBsdfSample sampled;
                REQUIRE(rr::SampleReferenceBsdf(grain, normalWorld, viewWorld, {selector, first, second}, sampled) ==
                        rhi::RasterStatus::Ready);
                if (sampled.Accepted == true)
                {
                    rr::ReferenceBsdfEvaluation matte;
                    rr::ReferenceBsdfEvaluation gold;
                    REQUIRE(rr::EvaluateReferenceBsdf(diffuse, normalWorld, viewWorld, sampled.Direction, matte) ==
                            rhi::RasterStatus::Ready);
                    REQUIRE(rr::EvaluateReferenceBsdf(conductor, normalWorld, viewWorld, sampled.Direction, gold) ==
                            rhi::RasterStatus::Ready);
                    const float32 density = matte.Pdf * (1 - mask) + gold.Pdf * mask;
                    const math::Vector3 value = matte.Value * (1 - mask) + gold.Value * mask;
                    CHECK(sampled.MisPdf == Catch::Approx(density).epsilon(RELATIVE_TOLERANCE));
                    CHECK(math::Distance(sampled.Weight, value * (sampled.Direction.Z / density)) <=
                          RELATIVE_TOLERANCE * (1 + math::Length(sampled.Weight)));
                    mixedAlbedo += static_cast<float64>(sampled.Weight.X);
                }
                for (const bool isGold : {false, true})
                {
                    rr::ReferenceBsdfSample lobe;
                    REQUIRE(rr::SampleReferenceBsdf(isGold == true ? conductor : diffuse,
                                                    normalWorld,
                                                    viewWorld,
                                                    {selector, first, second},
                                                    lobe) == rhi::RasterStatus::Ready);
                    (isGold == true ? goldAlbedo : matteAlbedo) += static_cast<float64>(lobe.Weight.X);
                }
            }
        }
        const float64 sampleCount = static_cast<float64>(SIDE * SIDE);
        const float64 weight = static_cast<float64>(mask);
        constexpr float64 ALBEDO_TOLERANCE = 0.01;
        CHECK(math::Abs(mixedAlbedo / sampleCount - ((1 - weight) * matteAlbedo + weight * goldAlbedo) / sampleCount) <
              ALBEDO_TOLERANCE);
    }
}

TEST_CASE("Closure programs reject a missing program and stay finite", "[renderer][rt1][materials][program]")
{
    const math::Vector3 normalWorld{0, 0, 1};
    const math::Vector3 viewWorld = MakeHemisphereDirection(0.8F, 0);
    const math::Vector3 lightWorld = MakeHemisphereDirection(0.6F, 2);
    rr::ReferenceBsdf material;
    material.Scattering.Model = program_format::MaterialModel::Program;
    rr::ReferenceBsdfEvaluation evaluation;
    CHECK(rr::EvaluateReferenceBsdf(material, normalWorld, viewWorld, lightWorld, evaluation) ==
          rhi::RasterStatus::InvalidDescription);
    MaterialProgram invalid = MakeMixProgram({1, 1, 1}, {1, 1, 1});
    invalid.Lobes[0].WeightRegister = program_format::MAX_MATERIAL_PROGRAM_REGISTERS;
    material.ProgramOrNull = &invalid;
    CHECK(rr::EvaluateReferenceBsdf(material, normalWorld, viewWorld, lightWorld, evaluation) ==
          rhi::RasterStatus::InvalidDescription);

    // Products of large constants clamp at the register limit instead of overflowing.
    MaterialProgram large;
    AddConstant(large, 0, {10000, 10000, 10000});
    AddInstruction(large, MaterialProgramOpcode::Multiply, 1, 0, 0);
    AddInstruction(large, MaterialProgramOpcode::Multiply, 1, 1, 1);
    AddLobe(large,
            {
                .Operation = MaterialLobeOperation::Diffuse,
                .WeightRegister = 1,
                .RoughnessRegister = program_format::NO_MATERIAL_PROGRAM_REGISTER,
            });
    REQUIRE(program_format::IsMaterialProgramValid(large) == true);
    material.ProgramOrNull = &large;
    REQUIRE(rr::EvaluateReferenceBsdf(material, normalWorld, viewWorld, lightWorld, evaluation) ==
            rhi::RasterStatus::Ready);
    CHECK(evaluation.Value.X == Catch::Approx(10000 / math::kPiF));

    // Zero weights make a black surface whose proposals are ordinary null samples.
    MaterialProgram black;
    AddConstant(black, 0, {-1, 0, -2});
    AddLobe(black,
            {
                .Operation = MaterialLobeOperation::Diffuse,
                .WeightRegister = 0,
                .RoughnessRegister = program_format::NO_MATERIAL_PROGRAM_REGISTER,
            });
    material.ProgramOrNull = &black;
    REQUIRE(rr::EvaluateReferenceBsdf(material, normalWorld, viewWorld, lightWorld, evaluation) ==
            rhi::RasterStatus::Ready);
    CHECK(evaluation.Value == math::Vector3{});
    CHECK(evaluation.Pdf == 0);
    rr::ReferenceBsdfSample sample;
    REQUIRE(rr::SampleReferenceBsdf(material, normalWorld, viewWorld, {0.5F, 0.5F, 0.5F}, sample) ==
            rhi::RasterStatus::Ready);
    CHECK(sample.Accepted == false);
}

namespace
{
/// Normal-incidence reflectance of a conductor with complex index eta + ik per channel, from the closed form
/// ((eta - 1)^2 + k^2) / ((eta + 1)^2 + k^2), independently of the renderer.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the real then imaginary index, as in MaterialProgramLobe.
math::Vector3 GetNormalConductorReflectance(const StaticArray<float32, program_format::MATERIAL_RGB_CHANNELS>& eta,
                                            const StaticArray<float32, program_format::MATERIAL_RGB_CHANNELS>& k)
{
    StaticArray<float32, program_format::MATERIAL_RGB_CHANNELS> reflectance{};
    for (usize channel = 0; channel < program_format::MATERIAL_RGB_CHANNELS; ++channel)
    {
        const float32 below = eta[channel] - 1;
        const float32 above = eta[channel] + 1;
        const float32 extinction = k[channel] * k[channel];
        reflectance[channel] = (below * below + extinction) / (above * above + extinction);
    }
    return {reflectance[0], reflectance[1], reflectance[2]};
}
} // namespace

// Hillaire and de Rousiers, "Unreal Engine Substrate: Authoring Materials That Matter", SIGGRAPH 2023 Advances,
// slide 59: a mix collapses by lerping diffuse albedo, F0 and roughness with the mix weight.
TEST_CASE("A closure program collapses to one slab by blending its lobe parameters",
          "[renderer][rt1][materials][program]")
{
    namespace fixtures = ludus::renderer_tests;
    constexpr float32 TOLERANCE = 1e-5F;
    // The weathered gold of closure-program-block.luscene.json: a rust diffuse lobe, a gold conductor weighted by
    // metallic and a cosine-power sheen weighted by lerp((0.3, 0.2, 0.1), rust, 0.5).
    const MaterialProgram parity = fixtures::MakeParityProgram();
    REQUIRE(program_format::IsMaterialProgramValid(parity) == true);
    rr::ReferenceBsdf weathered;
    weathered.Scattering.Model = program_format::MaterialModel::Program;
    weathered.ProgramOrNull = &parity;
    weathered.BaseColor = {0.6F, 0.3F, 0.1F};
    weathered.Metallic = 0.7F;
    weathered.Roughness = 0.35F;
    rr::ReferenceSurfaceSlab slab;
    REQUIRE(rr::CollapseReferenceProgram(weathered, slab) == rhi::RasterStatus::Ready);
    const math::Vector3 rust = weathered.BaseColor * (1 - weathered.Metallic);
    const math::Vector3 sheen = (math::Vector3{0.3F, 0.2F, 0.1F} + rust) * 0.5F;
    const math::Vector3 gold = GetNormalConductorReflectance(fixtures::GOLD_ETA, fixtures::GOLD_K);
    CHECK(math::Distance(slab.DiffuseReflectance, rust) < TOLERANCE);
    CHECK(math::Distance(slab.SpecularReflectance, gold * weathered.Metallic + sheen) < TOLERANCE);
    CHECK(slab.SpecularRoughness == Catch::Approx(weathered.Roughness));

    // The metallic-roughness approximation of the same inputs keeps the rust diffuse but loses most of the gold.
    const rr::ReferenceSurfaceSlab drawn =
        rr::ComputeMetallicRoughnessSlab(weathered.BaseColor, weathered.Metallic, weathered.Roughness);
    CHECK(math::Distance(drawn.DiffuseReflectance, rust) < TOLERANCE);
    CHECK(drawn.SpecularReflectance.X == Catch::Approx(0.04F * 0.3F + 0.6F * 0.7F));
    CHECK(drawn.SpecularReflectance.Z == Catch::Approx(0.04F * 0.3F + 0.1F * 0.7F));
    CHECK(drawn.SpecularRoughness == weathered.Roughness);
    CHECK(slab.SpecularReflectance.X - drawn.SpecularReflectance.X > 0.4F);

    // Cosine-power lobes with a nonzero exponent are specular; the roughness blend weights each by its contribution,
    // (0.6 * 0.2 + 0.2 * 0.6) / 0.8 = 0.3. A cosine-power lobe at roughness 1 has exponent zero, so it is diffuse,
    // like the Oren-Nayar lobe.
    MaterialProgram blend;
    AddConstant(blend, 0, {0.6F, 0.6F, 0.6F});
    AddConstant(blend, 1, {0.2F, 0.2F, 0.2F});
    AddConstant(blend, 2, {1, 1, 1});
    AddConstant(blend, 3, {0.1F, 0.1F, 0.1F});
    AddConstant(blend, 4, {0.05F, 0.05F, 0.05F});
    constexpr float32 POWER = 16;
    AddLobe(blend,
            {
                .Operation = MaterialLobeOperation::CosinePower,
                .WeightRegister = 0,
                .RoughnessRegister = 1,
                .Power = POWER,
            });
    AddLobe(blend,
            {
                .Operation = MaterialLobeOperation::CosinePower,
                .WeightRegister = 1,
                .RoughnessRegister = 0,
                .Power = POWER,
            });
    AddLobe(blend,
            {
                .Operation = MaterialLobeOperation::CosinePower,
                .WeightRegister = 3,
                .RoughnessRegister = 2,
                .Power = POWER,
            });
    AddLobe(blend, { .Operation = MaterialLobeOperation::OrenNayar, .WeightRegister = 4, .RoughnessRegister = 1 });
    REQUIRE(program_format::IsMaterialProgramValid(blend) == true);
    rr::ReferenceBsdf blended;
    blended.Scattering.Model = program_format::MaterialModel::Program;
    blended.ProgramOrNull = &blend;
    REQUIRE(rr::CollapseReferenceProgram(blended, slab) == rhi::RasterStatus::Ready);
    CHECK(math::Distance(slab.DiffuseReflectance, math::Vector3{0.15F, 0.15F, 0.15F}) < TOLERANCE);
    CHECK(math::Distance(slab.SpecularReflectance, math::Vector3{0.8F, 0.8F, 0.8F}) < TOLERANCE);
    CHECK(slab.SpecularRoughness == Catch::Approx(0.3F));

    // A program without a specular lobe keeps the default specular roughness of 1.
    const MaterialProgram orenNayar = fixtures::MakeOrenNayarProgram(fixtures::OREN_NAYAR_SIGMA_RADIANS);
    rr::ReferenceBsdf matte;
    matte.Scattering.Model = program_format::MaterialModel::Program;
    matte.ProgramOrNull = &orenNayar;
    matte.BaseColor = {0.2F, 0.4F, 0.6F};
    REQUIRE(rr::CollapseReferenceProgram(matte, slab) == rhi::RasterStatus::Ready);
    CHECK(math::Distance(slab.DiffuseReflectance, matte.BaseColor) < TOLERANCE);
    CHECK(slab.SpecularReflectance == math::Vector3{});
    CHECK(slab.SpecularRoughness == 1);

    // Other models, a missing program and invalid inputs fail and preserve the output.
    const rr::ReferenceSurfaceSlab kept = slab;
    rr::ReferenceBsdf diffuse;
    diffuse.Scattering.Model = program_format::MaterialModel::Diffuse;
    CHECK(rr::CollapseReferenceProgram(diffuse, slab) == rhi::RasterStatus::InvalidDescription);
    matte.ProgramOrNull = nullptr;
    CHECK(rr::CollapseReferenceProgram(matte, slab) == rhi::RasterStatus::InvalidDescription);
    weathered.Metallic = 2;
    CHECK(rr::CollapseReferenceProgram(weathered, slab) == rhi::RasterStatus::InvalidDescription);
    CHECK(slab.DiffuseReflectance == kept.DiffuseReflectance);
    CHECK(slab.SpecularReflectance == kept.SpecularReflectance);
    CHECK(slab.SpecularRoughness == kept.SpecularRoughness);
}

namespace
{
/// The published A coefficient, the reflectance at normal view for unit albedo.
float64 GetPublishedOrenNayarA(float64 sigma)
{
    const math::Vector3 normalWorld{0, 0, 1};
    return ludus::renderer_tests::EvaluatePublishedOrenNayar(sigma, normalWorld, normalWorld) * math::kPi;
}
rr::ReferenceBsdf MakeOrenNayarBsdf(const MaterialProgram& program, math::Vector3 albedo)
{
    rr::ReferenceBsdf material;
    material.Scattering.Model = program_format::MaterialModel::Program;
    material.ProgramOrNull = &program;
    material.BaseColor = albedo;
    return material;
}
} // namespace

TEST_CASE("An Oren-Nayar closure lobe matches the published qualitative model and its Lambertian limit",
          "[renderer][rt1][materials][program][oren-nayar]")
{
    namespace fixtures = ludus::renderer_tests;
    const math::Vector3 normalWorld{0, 0, 1};
    const math::Vector3 albedo{0.9F, 0.6F, 0.3F};
    constexpr float64 RELATIVE_TOLERANCE = 2e-5;
    constexpr usize VIEW_COUNT = 3;
    constexpr usize LIGHT_COUNT = 9;
    constexpr float32 VIEW_AZIMUTH = 0.4F;
    const StaticArray<math::Vector3, VIEW_COUNT> viewsWorld{{
        MakeHemisphereDirection(1, 0),
        MakeHemisphereDirection(0.7F, VIEW_AZIMUTH),
        MakeHemisphereDirection(0.2F, VIEW_AZIMUTH),
    }};
    // Light directions at three inclinations, in the view's plane (backscatter), across it, and opposite it.
    StaticArray<math::Vector3, LIGHT_COUNT> lightsWorld{};
    usize lightIndex = 0;
    for (const float32 lightCosine : {0.95F, 0.5F, 0.1F})
    {
        for (const float32 relativeAzimuth : {0.0F, 1.5F, 3.5F})
        {
            lightsWorld[lightIndex] = MakeHemisphereDirection(lightCosine, VIEW_AZIMUTH + relativeAzimuth);
            ++lightIndex;
        }
    }
    for (const float32 sigma : {0.0F, 0.2F, fixtures::OREN_NAYAR_SIGMA_RADIANS, 1.0F})
    {
        CAPTURE(sigma);
        const MaterialProgram program = fixtures::MakeOrenNayarProgram(sigma);
        REQUIRE(program_format::IsMaterialProgramValid(program) == true);
        const rr::ReferenceBsdf material = MakeOrenNayarBsdf(program, albedo);
        CHECK(program_format::SupportsFixedDimensionReflection(material.Scattering, program) == true);
        for (const math::Vector3& viewWorld : viewsWorld)
        {
            for (const math::Vector3& lightWorld : lightsWorld)
            {
                CAPTURE(viewWorld.Z, lightWorld.X, lightWorld.Y, lightWorld.Z);
                rr::ReferenceBsdfEvaluation evaluated;
                REQUIRE(rr::EvaluateReferenceBsdf(material, normalWorld, viewWorld, lightWorld, evaluated) ==
                        rhi::RasterStatus::Ready);
                const float64 expected = ludus::renderer_tests::EvaluatePublishedOrenNayar(static_cast<float64>(sigma),
                                                                                           viewWorld,
                                                                                           lightWorld);
                for (const usize channel : {usize{0}, usize{1}, usize{2}})
                {
                    const float64 reflectance = static_cast<float64>(channel == 0   ? albedo.X
                                                                     : channel == 1 ? albedo.Y
                                                                                    : albedo.Z);
                    const float64 value = static_cast<float64>(channel == 0   ? evaluated.Value.X
                                                               : channel == 1 ? evaluated.Value.Y
                                                                              : evaluated.Value.Z);
                    CHECK(math::Abs(value - reflectance * expected) <= RELATIVE_TOLERANCE * reflectance * expected);
                }
                CHECK(evaluated.Pdf == Catch::Approx(lightWorld.Z / math::kPiF).epsilon(1e-6));
                // Reciprocity: the model is symmetric in its two directions.
                rr::ReferenceBsdfEvaluation reversed;
                REQUIRE(rr::EvaluateReferenceBsdf(material, normalWorld, lightWorld, viewWorld, reversed) ==
                        rhi::RasterStatus::Ready);
                CHECK(math::Distance(reversed.Value, evaluated.Value) <= 1e-6F * math::Length(evaluated.Value));
            }
        }
    }
    // At zero roughness the lobe is the Lambertian control: A = 1 and B = 0.
    const MaterialProgram smooth = fixtures::MakeOrenNayarProgram(0);
    const rr::ReferenceBsdf limit = MakeOrenNayarBsdf(smooth, albedo);
    rr::ReferenceBsdf lambert;
    lambert.Scattering.Model = program_format::MaterialModel::Diffuse;
    lambert.BaseColor = albedo;
    // Sigma outside the admitted range clamps: below zero to the Lambertian limit and above it to one radian.
    const MaterialProgram negative = fixtures::MakeOrenNayarProgram(-0.3F);
    const MaterialProgram widest = fixtures::MakeOrenNayarProgram(program_format::MAX_OREN_NAYAR_SIGMA_RADIANS);
    const MaterialProgram beyond = fixtures::MakeOrenNayarProgram(2);
    const rr::ReferenceBsdf negativeBsdf = MakeOrenNayarBsdf(negative, albedo);
    const rr::ReferenceBsdf widestBsdf = MakeOrenNayarBsdf(widest, albedo);
    const rr::ReferenceBsdf beyondBsdf = MakeOrenNayarBsdf(beyond, albedo);
    for (const math::Vector3& viewWorld : viewsWorld)
    {
        for (const math::Vector3& lightWorld : lightsWorld)
        {
            rr::ReferenceBsdfEvaluation program;
            rr::ReferenceBsdfEvaluation typed;
            rr::ReferenceBsdfEvaluation clampedLow;
            rr::ReferenceBsdfEvaluation wide;
            rr::ReferenceBsdfEvaluation clampedHigh;
            REQUIRE(rr::EvaluateReferenceBsdf(limit, normalWorld, viewWorld, lightWorld, program) ==
                    rhi::RasterStatus::Ready);
            REQUIRE(rr::EvaluateReferenceBsdf(lambert, normalWorld, viewWorld, lightWorld, typed) ==
                    rhi::RasterStatus::Ready);
            REQUIRE(rr::EvaluateReferenceBsdf(negativeBsdf, normalWorld, viewWorld, lightWorld, clampedLow) ==
                    rhi::RasterStatus::Ready);
            REQUIRE(rr::EvaluateReferenceBsdf(widestBsdf, normalWorld, viewWorld, lightWorld, wide) ==
                    rhi::RasterStatus::Ready);
            REQUIRE(rr::EvaluateReferenceBsdf(beyondBsdf, normalWorld, viewWorld, lightWorld, clampedHigh) ==
                    rhi::RasterStatus::Ready);
            CHECK(math::Distance(program.Value, typed.Value) <= 1e-6F * math::Length(typed.Value));
            CHECK(program.Pdf == Catch::Approx(typed.Pdf).epsilon(1e-6));
            CHECK(clampedLow.Value == program.Value);
            CHECK(clampedHigh.Value == wide.Value);
        }
    }
}

TEST_CASE("Oren-Nayar retroreflection depends on the relative azimuth at fixed inclinations",
          "[renderer][rt1][materials][program][oren-nayar]")
{
    namespace fixtures = ludus::renderer_tests;
    const math::Vector3 normalWorld{0, 0, 1};
    const MaterialProgram program = fixtures::MakeOrenNayarProgram(fixtures::OREN_NAYAR_SIGMA_RADIANS);
    const rr::ReferenceBsdf material = MakeOrenNayarBsdf(program, {1, 1, 1});
    // An oblique incident direction 60 degrees from the normal, and two outgoing directions 45 degrees from it.
    const float64 incident = math::kPi / 3;
    const float64 outgoing = math::kPi / 4;
    const math::Vector3 lightWorld = MakeHemisphereDirection(static_cast<float32>(math::Cos(incident)), 0);
    const float64 sigma = static_cast<float64>(fixtures::OREN_NAYAR_SIGMA_RADIANS);
    const float64 a = GetPublishedOrenNayarA(sigma);
    const math::Vector3 backWorld = MakeHemisphereDirection(static_cast<float32>(math::Cos(outgoing)), 0);
    const math::Vector3 acrossWorld =
        MakeHemisphereDirection(static_cast<float32>(math::Cos(outgoing)), math::kPiF / 2);
    rr::ReferenceBsdfEvaluation back;
    rr::ReferenceBsdfEvaluation across;
    REQUIRE(rr::EvaluateReferenceBsdf(material, normalWorld, backWorld, lightWorld, back) == rhi::RasterStatus::Ready);
    REQUIRE(rr::EvaluateReferenceBsdf(material, normalWorld, acrossWorld, lightWorld, across) ==
            rhi::RasterStatus::Ready);
    // Same inclinations: in the light's plane, sin(alpha) tan(beta) = sin(60°) tan(45°) adds the B term; across the
    // plane the cosine of the relative azimuth is zero and only A remains.
    const float64 sigmaSquared = sigma * sigma;
    const float64 b = 0.45 * sigmaSquared / (sigmaSquared + 0.09);
    const float64 expectedBack = (a + b * math::Sin(incident) * math::Sin(outgoing) / math::Cos(outgoing)) / math::kPi;
    CHECK(static_cast<float64>(back.Value.X) == Catch::Approx(expectedBack).epsilon(1e-5));
    CHECK(static_cast<float64>(back.Value.X) ==
          Catch::Approx(ludus::renderer_tests::EvaluatePublishedOrenNayar(sigma, backWorld, lightWorld)).epsilon(1e-5));
    CHECK(static_cast<float64>(across.Value.X) == Catch::Approx(a / math::kPi).epsilon(1e-5));
    CHECK(back.Value.X > across.Value.X * 1.2F);
    // The density depends only on the incident cosine, so both directions share it.
    CHECK(back.Pdf == across.Pdf);
    // The Lambertian control has no azimuthal dependence at the same inclinations.
    const MaterialProgram smooth = fixtures::MakeOrenNayarProgram(0);
    const rr::ReferenceBsdf lambert = MakeOrenNayarBsdf(smooth, {1, 1, 1});
    REQUIRE(rr::EvaluateReferenceBsdf(lambert, normalWorld, backWorld, lightWorld, back) == rhi::RasterStatus::Ready);
    REQUIRE(rr::EvaluateReferenceBsdf(lambert, normalWorld, acrossWorld, lightWorld, across) ==
            rhi::RasterStatus::Ready);
    CHECK(back.Value.X == Catch::Approx(across.Value.X).epsilon(1e-6));
}

TEST_CASE("Oren-Nayar reflectance and its declared cosine density over the admitted roughness range",
          "[renderer][rt1][materials][program][oren-nayar]")
{
    const math::Vector3 normalWorld{0, 0, 1};
    constexpr usize SIDE = 96;
    // The published qualitative model returns more than the albedo near grazing view for small sigma: up to 1.5% at
    // sigma near 0.2 radians as the view approaches the horizon. It stays at most the albedo up to a 60 degree view.
    constexpr float64 GRAZING_EXCESS = 0.016;
    for (const float32 sigma : {0.0F, 0.1F, 0.2F, 0.35F, 0.5F, 0.75F, 1.0F})
    {
        CAPTURE(sigma);
        const MaterialProgram program = ludus::renderer_tests::MakeOrenNayarProgram(sigma);
        const rr::ReferenceBsdf material = MakeOrenNayarBsdf(program, {1, 1, 1});
        for (const float32 viewCosine : {1.0F, 0.5F, 0.1F})
        {
            CAPTURE(viewCosine);
            const math::Vector3 viewWorld = MakeHemisphereDirection(viewCosine, 0.3F);
            float64 energy = 0;
            float64 published = 0;
            float64 density = 0;
            float64 sampledEnergy = 0;
            usize accepted = 0;
            for (usize y = 0; y < SIDE; ++y)
            {
                const float32 cosine = (static_cast<float32>(y) + 0.5F) / static_cast<float32>(SIDE);
                for (usize x = 0; x < SIDE; ++x)
                {
                    const float32 azimuthSample = (static_cast<float32>(x) + 0.5F) / static_cast<float32>(SIDE);
                    const math::Vector3 lightWorld = MakeHemisphereDirection(cosine, math::kTauF * azimuthSample);
                    rr::ReferenceBsdfEvaluation evaluated;
                    REQUIRE(rr::EvaluateReferenceBsdf(material, normalWorld, viewWorld, lightWorld, evaluated) ==
                            rhi::RasterStatus::Ready);
                    energy += static_cast<float64>(evaluated.Value.X * cosine) * math::kTau;
                    published += ludus::renderer_tests::EvaluatePublishedOrenNayar(static_cast<float64>(sigma),
                                                                                   viewWorld,
                                                                                   lightWorld) *
                                 static_cast<float64>(cosine) * math::kTau;
                    density += static_cast<float64>(evaluated.Pdf) * math::kTau;
                    // The declared proposal is the cosine-weighted hemisphere; every proposal is accepted.
                    rr::ReferenceBsdfSample sampled;
                    REQUIRE(rr::SampleReferenceBsdf(material,
                                                    normalWorld,
                                                    viewWorld,
                                                    {0.5F, cosine, azimuthSample},
                                                    sampled) == rhi::RasterStatus::Ready);
                    REQUIRE(sampled.Accepted == true);
                    ++accepted;
                    rr::ReferenceBsdfEvaluation matched;
                    REQUIRE(rr::EvaluateReferenceBsdf(material, normalWorld, viewWorld, sampled.Direction, matched) ==
                            rhi::RasterStatus::Ready);
                    CHECK(sampled.Evaluation.Pdf == matched.Pdf);
                    CHECK(sampled.MisPdf == matched.Pdf);
                    CHECK(matched.Pdf == Catch::Approx(sampled.Direction.Z / math::kPiF).epsilon(1e-5));
                    CHECK(math::Distance(sampled.Weight, matched.Value * (sampled.Direction.Z / matched.Pdf)) <=
                          1e-5F * math::Length(sampled.Weight));
                    sampledEnergy += static_cast<float64>(sampled.Weight.X);
                }
            }
            const float64 cellCount = static_cast<float64>(SIDE * SIDE);
            energy /= cellCount;
            published /= cellCount;
            density /= cellCount;
            sampledEnergy /= static_cast<float64>(accepted);
            CAPTURE(energy, published, sampledEnergy);
            // The same quadrature of the renderer's vector form and of the published angular form.
            CHECK(math::Abs(energy - published) <= 1e-5);
            // The cosine density integrates to one; its sampled reflectance agrees with the integrated one.
            CHECK(math::Abs(density - 1) <= 1e-3);
            CHECK(math::Abs(sampledEnergy - energy) <= 0.01);
            if (viewCosine == 1)
            {
                // At normal view beta is zero, so the reflectance is A.
                CHECK(math::Abs(energy - GetPublishedOrenNayarA(static_cast<float64>(sigma))) <= 1e-3);
            }
            // The Lambertian limit sums to one up to float32 rounding.
            constexpr float64 ROUNDING = 1e-6;
            CHECK(energy <= (viewCosine >= 0.5F ? 1 + ROUNDING : 1 + GRAZING_EXCESS));
        }
    }
}
