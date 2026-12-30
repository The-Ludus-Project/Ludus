#include "anisotropic_ggx_oracle.h"
#include "anisotropic_ggx_probe.h"
#include "compute_buffer_probe.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/reference.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace oracle = ludus::renderer_tests;

struct DirectionalGgxProbe final
{
    math::Vector4 ViewTangent;
    math::Vector4 LightTangent;
    math::Vector4 WidthsAndResult;
};
constexpr uint32 PROBE_COUNT = 4;
constexpr usize PROBE_WORD_COUNT = 3;
static_assert(sizeof(DirectionalGgxProbe) == sizeof(math::Vector4) * PROBE_WORD_COUNT);
} // namespace

TEST_CASE("GPU directional GGX PDF agrees with an independent reflection Jacobian",
          "[renderer][gpu][reference-compute][materials][anisotropy]")
{
    const math::Vector3 normalTangent{0, 0, 1};
    constexpr oracle::DistributionWidths WIDTHS{0.25, 0.7};
    StaticArray<DirectionalGgxProbe, PROBE_COUNT> probes{};
    StaticArray<float64, PROBE_COUNT> expected{};
    constexpr StaticArray<float32, PROBE_COUNT> AZIMUTH_TURNS{{0.017F, 0.27F, 0.531F, 0.983F}};
    constexpr float32 AZIMUTH_COMPONENT_TOLERANCE = 1e-6F;
    renderer::ReferenceBsdf conductor;
    conductor.Scattering.Model = ludus::content::scene_format::MaterialModel::Conductor;
    conductor.Scattering.AlphaU = static_cast<float32>(WIDTHS.X);
    conductor.Scattering.AlphaV = static_cast<float32>(WIDTHS.Y);
    conductor.TangentWorld = {1, 0, 0, 1};
    for (usize index = 0; index < probes.GetSize(); ++index)
    {
        const float64 height = index < PROBE_COUNT / 2 ? 0.5 : 0.025;
        const math::Vector3d viewTangent = oracle::NormalizeAnisotropyProbe(
            index % 2 == 0 ? math::Vector3d{1, 0.12, height} : math::Vector3d{0.12, 1, height});
        const math::Vector3d lightTangent = oracle::NormalizeAnisotropyProbe(
            index % 2 == 0 ? math::Vector3d{-1, 0.27, height * 0.8} : math::Vector3d{0.27, -1, height * 0.8});
        const math::Vector3d halfTangent = oracle::NormalizeAnisotropyProbe(viewTangent + lightTangent);
        expected[index] = oracle::EvaluateVisibleNormalDensity(WIDTHS, viewTangent, halfTangent) *
                          oracle::MeasureReflectionJacobian(viewTangent, lightTangent);
        const math::Vector3 view = oracle::ConvertAnisotropyProbe(viewTangent);
        const math::Vector3 light = oracle::ConvertAnisotropyProbe(lightTangent);
        probes[index] = {
            {view.X, view.Y, view.Z, 0},
            {light.X, light.Y, light.Z, 0},
            {conductor.Scattering.AlphaU, conductor.Scattering.AlphaV, 0, AZIMUTH_TURNS[index]},
        };
        renderer::ReferenceBsdfEvaluation evaluation;
        REQUIRE(renderer::EvaluateReferenceBsdf(conductor, normalTangent, view, light, evaluation) ==
                rhi::RasterStatus::Ready);
        CAPTURE(index, expected[index]);
        CHECK(evaluation.Pdf == Catch::Approx(expected[index]).epsilon(2e-5));
    }
    oracle::RunComputeBufferProbe(ludus::shaders::anisotropic_ggx_probe::Compute(),
                                  PROBE_COUNT,
                                  {reinterpret_cast<uint8*>(probes.GetData()), sizeof(probes)});
    for (usize index = 0; index < probes.GetSize(); ++index)
    {
        CAPTURE(index, expected[index]);
        CHECK(probes[index].WidthsAndResult.Z == Catch::Approx(expected[index]).epsilon(2e-5));
        const float32 azimuthRadians = AZIMUTH_TURNS[index] * math::kTauF;
        CHECK(math::Abs(probes[index].ViewTangent.W - math::Cos(azimuthRadians)) <= AZIMUTH_COMPONENT_TOLERANCE);
        CHECK(math::Abs(probes[index].LightTangent.W - math::Sin(azimuthRadians)) <= AZIMUTH_COMPONENT_TOLERANCE);
    }
}

TEST_CASE("GPU directional GGX disk-warp and spherical-cap proposals match analytic normal view and grazing mass",
          "[renderer][gpu][reference-compute][materials][anisotropy]")
{
    constexpr uint32 WIDTH_PAIR_COUNT = 6;
    constexpr uint32 VIEW_COUNT = 5;
    constexpr uint32 PROPOSAL_COUNT = 2;
    constexpr uint32 CASE_COUNT = WIDTH_PAIR_COUNT * VIEW_COUNT * PROPOSAL_COUNT;
    constexpr float32 PROPOSAL_MODE_DISK_WARP = 1;
    constexpr float32 PROPOSAL_MODE_SPHERICAL_CAP = 2;
    constexpr float64 QUADRATURE_TOLERANCE = 0.002;
    constexpr float64 NORMAL_ACCEPTANCE_TOLERANCE = 0.007;
    constexpr float64 OBLIQUE_ACCEPTANCE_TOLERANCE = 0.01;
    const StaticArray<oracle::DistributionWidths, WIDTH_PAIR_COUNT> widthPairs{{
        {0.25, 0.7},
        {0.7, 0.25},
        {0.49, 0.51},
        {0.05, 0.95},
        {0.7, 0.7},
        {1.0, 1.0},
    }};
    const StaticArray<math::Vector3d, VIEW_COUNT> views{{
        {0, 0, 1},
        oracle::NormalizeAnisotropyProbe({1, 0, 0.5}),
        oracle::NormalizeAnisotropyProbe({0, 1, 0.5}),
        oracle::NormalizeAnisotropyProbe({1, 0, 0.025}),
        oracle::NormalizeAnisotropyProbe({0, 1, 0.025}),
    }};

    StaticArray<DirectionalGgxProbe, CASE_COUNT> probes{};
    StaticArray<float64, CASE_COUNT> expectedUpper{};
    StaticArray<float64, CASE_COUNT> expectedLower{};
    usize cursor = 0;
    for (usize widthIndex = 0; widthIndex < WIDTH_PAIR_COUNT; ++widthIndex)
    {
        const oracle::DistributionWidths widths = widthPairs[widthIndex];
        for (usize viewIndex = 0; viewIndex < VIEW_COUNT; ++viewIndex)
        {
            const math::Vector3d viewTangent = views[viewIndex];
            const math::Vector3 view = oracle::ConvertAnisotropyProbe(viewTangent);
            const oracle::ReflectionHemisphereMass mass = oracle::IntegrateReflectionMassStretched(widths, viewTangent);
            CHECK(math::Abs(mass.Upper + mass.Lower - 1) < QUADRATURE_TOLERANCE);
            float64 referenceUpper = mass.Upper;
            if (viewIndex == 0)
            {
                referenceUpper = oracle::EvaluateAnalyticNormalViewAcceptance(widths);
                CHECK(math::Abs(mass.Upper - referenceUpper) < QUADRATURE_TOLERANCE);
            }
            for (usize proposalIndex = 0; proposalIndex < PROPOSAL_COUNT; ++proposalIndex)
            {
                const float32 mode = proposalIndex == 0 ? PROPOSAL_MODE_DISK_WARP : PROPOSAL_MODE_SPHERICAL_CAP;
                probes[cursor] = {
                    {view.X, view.Y, view.Z, 0},
                    {0, 0, mode, 0},
                    {static_cast<float32>(widths.X), static_cast<float32>(widths.Y), -1, 0},
                };
                expectedUpper[cursor] = referenceUpper;
                expectedLower[cursor] = 1 - referenceUpper;
                ++cursor;
            }
        }
    }
    REQUIRE(cursor == CASE_COUNT);
    oracle::RunComputeBufferProbe(ludus::shaders::anisotropic_ggx_probe::Compute(),
                                  CASE_COUNT,
                                  {reinterpret_cast<uint8*>(probes.GetData()), sizeof(probes)});
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const usize viewIndex = (index / PROPOSAL_COUNT) % VIEW_COUNT;
        const float64 tolerance = viewIndex == 0 ? NORMAL_ACCEPTANCE_TOLERANCE : OBLIQUE_ACCEPTANCE_TOLERANCE;
        const float64 accepted = static_cast<float64>(probes[index].WidthsAndResult.Z);
        const float64 nullFraction = 1 - accepted;
        CAPTURE(index,
                viewIndex,
                probes[index].LightTangent.Z,
                probes[index].WidthsAndResult.X,
                probes[index].WidthsAndResult.Y,
                accepted,
                nullFraction,
                expectedUpper[index],
                expectedLower[index]);
        CHECK(math::Abs(accepted - expectedUpper[index]) <= tolerance);
        CHECK(math::Abs(nullFraction - expectedLower[index]) <= tolerance);
    }
}
