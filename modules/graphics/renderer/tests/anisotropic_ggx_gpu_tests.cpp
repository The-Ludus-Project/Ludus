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
