// The raster profile's hemispherical diffuse weight against independent high-sample integration of the
// Fresnel-weighted Lambert lobe, and the mesh-light diffuse that reuses the weight against the same lobe integrated
// over the emitter.

#include "../src/internal/raster_mesh_lights.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/lighting.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace internal = renderer::internal;

constexpr float64 HALF = 0.5;
constexpr float32 DIELECTRIC_F0 = 0.04F;
constexpr math::Vector3 NORMAL_WORLD{0, 0, 1};
constexpr math::Vector3 WHITE{1, 1, 1};

/// Midpoint integration of A(viewCosine) in binary64 with the Lambert cosine mapped out: incident directions are
/// uniform in azimuth and in squared sine, so their projections cover the unit disk evenly.
template <usize StrataPerAxis>
[[nodiscard]] float64 IntegrateTransmission(float64 viewCosine) noexcept
{
    const float64 viewSine = math::Sqrt(1 - viewCosine * viewCosine);
    float64 total = 0;
    for (usize row = 0; row < StrataPerAxis; ++row)
    {
        const float64 sineSquared = (static_cast<float64>(row) + HALF) / static_cast<float64>(StrataPerAxis);
        const float64 sine = math::Sqrt(sineSquared);
        const float64 cosine = math::Sqrt(1 - sineSquared);
        for (usize column = 0; column < StrataPerAxis; ++column)
        {
            // The integrand is symmetric about the view plane, so half a turn suffices.
            const float64 azimuth =
                math::kPi * (static_cast<float64>(column) + HALF) / static_cast<float64>(StrataPerAxis);
            const float64 lightView = viewSine * sine * math::Cos(azimuth) + viewCosine * cosine;
            // For unit l and v, l.h = sqrt((1 + l.v) / 2).
            const float64 complement = 1 - math::Sqrt(HALF * (1 + lightView));
            const float64 square = complement * complement;
            total += 1 - square * square * complement;
        }
    }
    return total / static_cast<float64>(StrataPerAxis * StrataPerAxis);
}

/// A square emitter facing the receiver at the origin from one metre away.
struct EmitterCase final
{
    float32 InclinationDegrees = 0;
    float32 AzimuthDegrees = 0;
    float32 HalfExtentMetres = 0;
};

struct DiffuseRadiance final
{
    float32 Raster = 0;
    float32 Reference = 0;
};

[[nodiscard]] float32 GetDiffuseBrdfCosine(math::Vector3 viewWorld, math::Vector3 lightWorld)
{
    // A dielectric's specular lobe does not depend on its base colour, so the difference is the diffuse lobe.
    math::Vector3 white;
    math::Vector3 black;
    REQUIRE(renderer::EvaluateLitBrdf(WHITE, 0, 1, NORMAL_WORLD, viewWorld, lightWorld, white) ==
            rhi::RasterStatus::Ready);
    REQUIRE(renderer::EvaluateLitBrdf({}, 0, 1, NORMAL_WORLD, viewWorld, lightWorld, black) ==
            rhi::RasterStatus::Ready);
    return white.X - black.X;
}

[[nodiscard]] DiffuseRadiance MeasureEmitter(const EmitterCase& emitter, float32 viewCosine)
{
    constexpr usize CORNER_COUNT = 4;
    constexpr usize INDEX_COUNT = 6;
    constexpr usize STRATA = 64;
    const float32 inclination = math::DegreesToRadians(emitter.InclinationDegrees);
    const float32 azimuth = math::DegreesToRadians(emitter.AzimuthDegrees);
    const math::Vector3 centreWorld{math::Sin(inclination) * math::Cos(azimuth),
                                    math::Sin(inclination) * math::Sin(azimuth),
                                    math::Cos(inclination)};
    const math::Vector3 acrossWorld{math::Cos(inclination) * math::Cos(azimuth),
                                    math::Cos(inclination) * math::Sin(azimuth),
                                    -math::Sin(inclination)};
    const math::Vector3 rightWorld = acrossWorld * emitter.HalfExtentMetres;
    const math::Vector3 upWorld = math::Cross(centreWorld, acrossWorld) * emitter.HalfExtentMetres;
    // Wound so that the emitting side faces the origin.
    const StaticArray<math::Vector3, CORNER_COUNT> corners{{centreWorld - rightWorld - upWorld,
                                                            centreWorld - rightWorld + upWorld,
                                                            centreWorld + rightWorld + upWorld,
                                                            centreWorld + rightWorld - upWorld}};
    constexpr StaticArray<uint32, INDEX_COUNT> INDICES{{0, 1, 2, 0, 2, 3}};
    renderer::SceneShaderMaterial material;
    material.Emission = WHITE;
    Array<math::Vector4> words;
    uint32 recordCount = 0;
    REQUIRE(internal::AppendRasterMeshLights({corners.GetData(), CORNER_COUNT, INDICES.GetData(), INDEX_COUNT},
                                             {},
                                             material,
                                             words,
                                             recordCount) == rhi::RasterStatus::Ready);
    REQUIRE(recordCount == 1);
    const math::Vector3 viewWorld{math::Sqrt(1 - viewCosine * viewCosine), 0, viewCosine};
    const BorrowedView<const math::Vector4> record{words.GetData(), words.GetSize()};
    DiffuseRadiance result;
    result.Raster = internal::EvaluateRasterMeshLight(record, {}, NORMAL_WORLD, viewWorld, WHITE, 0, 1).X -
                    internal::EvaluateRasterMeshLight(record, {}, NORMAL_WORLD, viewWorld, {}, 0, 1).X;
    float64 total = 0;
    for (usize row = 0; row < STRATA; ++row)
    {
        for (usize column = 0; column < STRATA; ++column)
        {
            const float32 right = (2 * static_cast<float32>(column) + 1) / STRATA - 1;
            const float32 up = (2 * static_cast<float32>(row) + 1) / STRATA - 1;
            const math::Vector3 pointWorld = centreWorld + rightWorld * right + upWorld * up;
            const float32 distanceSquared = math::LengthSquared(pointWorld);
            const math::Vector3 lightWorld = pointWorld / math::Sqrt(distanceSquared);
            const float32 solidAngleDensity = math::Dot(lightWorld, centreWorld) / distanceSquared;
            total += static_cast<float64>(GetDiffuseBrdfCosine(viewWorld, lightWorld) * solidAngleDensity);
        }
    }
    const float32 area = 4 * emitter.HalfExtentMetres * emitter.HalfExtentMetres;
    result.Reference = static_cast<float32>(total / (STRATA * STRATA)) * area;
    REQUIRE(result.Reference > 0);
    return result;
}
} // namespace

TEST_CASE("Lit diffuse transmission fits the integrated Fresnel-weighted Lambert over every view cosine",
          "[renderer][lit-diffuse]")
{
    constexpr usize COSINE_STEPS = 100;
    constexpr usize COARSE_STRATA = 128;
    constexpr usize FINE_STRATA = 256;
    // Declared before measuring; the documented maximum error of the fit is 7.2e-5.
    constexpr float64 FIT_TOLERANCE = 1e-4;
    constexpr float64 INTEGRATION_TOLERANCE = 1e-5;
    float64 largestError = 0;
    float64 largestRefinement = 0;
    float32 previous = 0;
    for (usize step = 0; step <= COSINE_STEPS; ++step)
    {
        const float64 viewCosine = static_cast<float64>(step) / COSINE_STEPS;
        const float64 reference = IntegrateTransmission<FINE_STRATA>(viewCosine);
        largestRefinement =
            math::Max(largestRefinement, math::Abs(reference - IntegrateTransmission<COARSE_STRATA>(viewCosine)));
        const float32 fitted = renderer::ComputeLitDiffuseTransmission(static_cast<float32>(viewCosine));
        largestError = math::Max(largestError, math::Abs(static_cast<float64>(fitted) - reference));
        // Never brighter than a white Lambert surface, and never darker towards the normal.
        CHECK(fitted <= 1);
        CHECK(fitted >= previous);
        previous = fitted;
    }
    CAPTURE(largestError, largestRefinement);
    CHECK(largestRefinement < INTEGRATION_TOLERANCE);
    CHECK(largestError < FIT_TOLERANCE);
    constexpr float32 OUTSIDE_COSINE = 2;
    CHECK(renderer::ComputeLitDiffuseTransmission(-1) == renderer::ComputeLitDiffuseTransmission(0));
    CHECK(renderer::ComputeLitDiffuseTransmission(OUTSIDE_COSINE) == renderer::ComputeLitDiffuseTransmission(1));
}

TEST_CASE("Raster mesh-light diffuse keeps the reference's radiance at grazing views within its declared error",
          "[renderer][mesh-area][lit-diffuse]")
{
    // The raster term multiplies the exact form factor by (1 - F0) A(n.v), the lobe's mean over the hemisphere rather
    // than over the emitter. These bounds are the declared approximation error (render-graph-authoring.md).
    constexpr float32 SAME_SIDE_TOLERANCE = 0.03F;
    constexpr float32 OPPOSITE_SIDE_TOLERANCE = 0.2F;
    constexpr float32 OPPOSITE_DEGREES = 180;
    float32 largestSameSide = 0;
    float32 largestOppositeSide = 0;
    float32 largestViewFresnel = 0;
    for (const float32 inclination : {0.0F, 30.0F, 60.0F})
    {
        for (const float32 azimuth : {0.0F, 90.0F, OPPOSITE_DEGREES})
        {
            for (const float32 halfExtent : {0.1F, 1.0F})
            {
                for (const float32 viewCosine : {1.0F, 0.5F, 0.2F, 0.1F})
                {
                    const DiffuseRadiance radiance = MeasureEmitter({inclination, azimuth, halfExtent}, viewCosine);
                    const float32 error = math::Abs(radiance.Raster / radiance.Reference - 1);
                    CAPTURE(inclination, azimuth, halfExtent, viewCosine, radiance.Raster, radiance.Reference);
                    const bool isOppositeSide = azimuth == OPPOSITE_DEGREES && inclination > 0;
                    float32& largest = isOppositeSide == true ? largestOppositeSide : largestSameSide;
                    largest = math::Max(largest, error);
                    CHECK(error <= (isOppositeSide == true ? OPPOSITE_SIDE_TOLERANCE : SAME_SIDE_TOLERANCE));
                    // The former weight, 1 - F(n.v), for the record.
                    const float32 complement = 1 - viewCosine;
                    const float32 square = complement * complement;
                    const float32 formerWeight = (1 - DIELECTRIC_F0) * (1 - square * square * complement);
                    const float32 weight = (1 - DIELECTRIC_F0) * renderer::ComputeLitDiffuseTransmission(viewCosine);
                    largestViewFresnel =
                        math::Max(largestViewFresnel,
                                  math::Abs(radiance.Raster / weight * formerWeight / radiance.Reference - 1));
                }
            }
        }
    }
    CAPTURE(largestSameSide, largestOppositeSide, largestViewFresnel);
    // The former view-angle Fresnel lost more than half of the light.
    CHECK(largestViewFresnel > OPPOSITE_SIDE_TOLERANCE);
}
