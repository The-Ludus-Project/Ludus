#include "../src/internal/reference_fiber.h"
#include "../src/internal/reference_strand_scene.h"
#include "reference_strand_intersection_fixture.h"

#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>

using namespace ludus::foundation;
namespace fiber = ludus::graphics::renderer::internal;

namespace
{
constexpr float32 INDEX = 1.55F;
constexpr float32 STANDARD_VARIANCE = 0.085F;
constexpr float32 NARROW_VARIANCE = 0.002F;
constexpr float32 AZIMUTHAL_SCALE = 0.11F;
constexpr float32 TILT_RADIANS = 0.035F;
constexpr float32 OFFSET = 0.42F;
constexpr float32 NORMAL_VIEW_SINE = 0.25F;
constexpr float32 GRAZING_VIEW_SINE = 0.98480775F;
constexpr float32 ENERGY_TOLERANCE = 0.005F;
constexpr usize LONGITUDINAL_CELLS = 2048;
constexpr usize AZIMUTH_CELLS = 128;
constexpr float32 GRAZING_BIN_END = -0.96875F;
constexpr uint32 BIN_SAMPLES = 16384;

math::Vector3 MakeFiberDirection(float32 sine, float32 azimuth) noexcept
{
    const float32 cosine = math::Sqrt((1 - sine) * (1 + sine));
    return {sine, cosine * math::Cos(azimuth), cosine * math::Sin(azimuth)};
}

struct Integral final
{
    float64 Pdf = 0;
    float64 GrazingBinPdf = 0;
    StaticArray<math::Vector3d, LUDUS_FIBER_LOBE_COUNT> Lobes;
};

Integral IntegrateFiber(const fiber::ReferenceFiberParameters& parameters, float32 viewSine)
{
    const math::Vector3 viewTangent = MakeFiberDirection(viewSine, 0);
    constexpr float32 SINE_STEP = 2.0F / LONGITUDINAL_CELLS;
    constexpr float32 PHI_STEP = math::kTauF / AZIMUTH_CELLS;
    constexpr float64 SOLID_ANGLE = float64(SINE_STEP) * float64(PHI_STEP);
    Integral integral;
    for (usize elevation = 0; elevation < LONGITUDINAL_CELLS; ++elevation)
    {
        const float32 sine = -1 + (static_cast<float32>(elevation) + 0.5F) * SINE_STEP;
        for (usize azimuth = 0; azimuth < AZIMUTH_CELLS; ++azimuth)
        {
            const float32 phi = (static_cast<float32>(azimuth) + 0.5F) * PHI_STEP;
            const fiber::ReferenceFiberEvaluation evaluation =
                fiber::EvaluateReferenceFiber(parameters, OFFSET, viewTangent, MakeFiberDirection(sine, phi));
            integral.Pdf += SOLID_ANGLE * float64(evaluation.Pdf);
            if (sine < GRAZING_BIN_END)
            {
                integral.GrazingBinPdf += SOLID_ANGLE * float64(evaluation.Pdf);
            }
            for (usize order = 0; order < LUDUS_FIBER_LOBE_COUNT; ++order)
            {
                const math::Vector3 value = evaluation.Lobes[order];
                integral.Lobes[order] =
                    integral.Lobes[order] +
                    math::Vector3d{float64(value.X), float64(value.Y), float64(value.Z)} * SOLID_ANGLE;
            }
        }
    }
    return integral;
}
[[nodiscard]] float64 ComputeLosslessReflectance(float32 viewSine) noexcept
{
    const float64 sine = float64(viewSine);
    const float64 offset = float64(OFFSET);
    const float64 index = float64(INDEX);
    const float64 incidence = math::Sqrt((1 - sine * sine) * (1 - offset * offset));
    const float64 transmitted = math::Sqrt(1 - (1 - incidence * incidence) / (index * index));
    const float64 parallel = (index * incidence - transmitted) / (index * incidence + transmitted);
    const float64 perpendicular = (incidence - index * transmitted) / (incidence + index * transmitted);
    return 0.5 * (parallel * parallel + perpendicular * perpendicular);
}

struct LongitudinalLobe final
{
    float64 ViewRadians;
    float64 Variance;
};

// Integrate the azimuth of the spherical longitudinal proposal directly.
// This avoids the implementation's scaled Bessel approximation.
[[nodiscard]] float64 IntegrateLongitudinalProfile(float64 incidentRadians, const LongitudinalLobe& lobe) noexcept
{
    constexpr usize QUADRATURE_POINTS = 128;
    constexpr float64 ANGLE_STEP = math::kTau / QUADRATURE_POINTS;
    const float64 aligned = math::Cos(incidentRadians) * math::Abs(math::Cos(lobe.ViewRadians));
    const float64 opposite = -math::Sin(incidentRadians) * math::Sin(lobe.ViewRadians);
    float64 sum = 0;
    for (usize i = 0; i < QUADRATURE_POINTS; ++i)
    {
        const float64 angle = (float64(i) + 0.5) * ANGLE_STEP;
        sum += math::Exp((aligned * math::Cos(angle) + opposite - 1) / lobe.Variance);
    }
    return sum / (QUADRATURE_POINTS * lobe.Variance * (1 - math::Exp(-2 / lobe.Variance)));
}

struct AngularProfile final
{
    float64 PeakRadians = 0;
    float64 WidthRadians = 0;
};

template <typename Scalar, usize Count>
[[nodiscard]] AngularProfile
MeasureAngularProfile(const StaticArray<Scalar, Count>& values, float64 startRadians, float64 stepRadians) noexcept
{
    usize peak = 0;
    for (usize i = 1; i < Count; ++i)
    {
        if (values[i] > values[peak])
        {
            peak = i;
        }
    }
    const Scalar half = Scalar{0.5} * values[peak];
    usize left = peak;
    while (left > 0 && values[left - 1] >= half)
    {
        --left;
    }
    usize right = peak;
    while (right + 1 < Count && values[right + 1] >= half)
    {
        ++right;
    }
    return {startRadians + float64(peak) * stepRadians, float64(right - left) * stepRadians};
}

void CheckGrazingBin(const fiber::ReferenceFiberParameters& parameters, float64 expected)
{
    constexpr math::RandomKey KEY{0x6669626572706466ULL};
    constexpr uint64 FIRST_SEED = 17;
    constexpr uint64 SECOND_SEED = 71;
    constexpr float64 STATISTICAL_DEVIATIONS = 6;
    constexpr float64 QUADRATURE_TOLERANCE = 0.002;
    const math::Vector3 viewTangent = MakeFiberDirection(GRAZING_VIEW_SINE, 0);
    for (const uint64 scope : {FIRST_SEED, SECOND_SEED})
    {
        uint32 observed = 0;
        for (uint32 i = 0; i < BIN_SAMPLES; ++i)
        {
            const math::Vector4 draws{math::SampleFloat01(KEY, {scope, i, 0}),
                                      math::SampleFloat01(KEY, {scope, i, 1}),
                                      math::SampleFloat01(KEY, {scope, i, 2}),
                                      math::SampleFloat01(KEY, {scope, i, 3})};
            const fiber::ReferenceFiberSample sample =
                fiber::SampleReferenceFiber(parameters, OFFSET, viewTangent, draws);
            REQUIRE(math::IsFinite(sample.Weight) == true);
            REQUIRE(sample.Pdf > 0);
            observed += sample.DirectionTangent.X < GRAZING_BIN_END ? 1u : 0u;
        }
        const float64 empirical = float64(observed) / BIN_SAMPLES;
        const float64 uncertainty = math::Sqrt(expected * (1 - expected) / BIN_SAMPLES);
        CAPTURE(scope, empirical, expected, uncertainty);
        CHECK(math::Abs(empirical - expected) <= STATISTICAL_DEVIATIONS * uncertainty + QUADRATURE_TOLERANCE);
    }
}
} // namespace

TEST_CASE("Reference fiber normalizes its proposal and preserves lossless energy", "[renderer][reference-fiber]")
{
    for (const float32 viewSine : {NORMAL_VIEW_SINE, GRAZING_VIEW_SINE})
    {
        for (const float32 variance : {NARROW_VARIANCE, STANDARD_VARIANCE})
        {
            CAPTURE(viewSine, variance);
            const fiber::ReferenceFiberParameters parameters{{}, INDEX, variance, AZIMUTHAL_SCALE, TILT_RADIANS};
            REQUIRE(fiber::IsReferenceFiberValid(parameters) == true);
            const Integral integral = IntegrateFiber(parameters, viewSine);
            const float64 reflection = ComputeLosslessReflectance(viewSine);
            const float64 transmission = (1 - reflection) * (1 - reflection);
            const float64 oneInternalReflection = transmission * reflection;
            const float64 tail = oneInternalReflection * reflection / (1 - reflection);
            const StaticArray<float64, LUDUS_FIBER_LOBE_COUNT> expected{
                {reflection, transmission, oneInternalReflection, tail}};
            float64 energy = 0;
            for (usize order = 0; order < expected.GetSize(); ++order)
            {
                const float64 value = integral.Lobes[order].X;
                CAPTURE(order, value, expected[order]);
                CHECK(math::Abs(value - expected[order]) < float64(ENERGY_TOLERANCE));
                energy += value;
            }
            CHECK(math::Abs(energy - 1) < float64(ENERGY_TOLERANCE));
            CHECK(math::Abs(integral.Pdf - 1) < float64(ENERGY_TOLERANCE));
            if (viewSine == GRAZING_VIEW_SINE)
            {
                CheckGrazingBin(parameters, integral.GrazingBinPdf);
            }
        }
    }
}

TEST_CASE("Reference fiber resolves the three directional lobes", "[renderer][reference-fiber]")
{
    constexpr usize SHAPE_SAMPLES = 720;
    constexpr usize DIRECTIONAL_ORDERS = LUDUS_FIBER_INTERNAL_TAIL;
    constexpr float64 ELEVATION_STEP = math::kPi / SHAPE_SAMPLES;
    constexpr float64 AZIMUTH_STEP = math::kTau / SHAPE_SAMPLES;
    // At the exact poles the direction has no azimuth. Use bin centers for lobe slices.
    constexpr float64 FIRST_ELEVATION = -math::kHalfPi + 0.5 * ELEVATION_STEP;
    constexpr float64 RELATIVE_SHAPE_TOLERANCE = 0.002;
    constexpr float64 CAMERA_AZIMUTH = 0.3;
    constexpr math::Vector3 ABSORPTION{0.45F, 0.9F, 1.3F};
    const fiber::ReferenceFiberParameters parameters{ABSORPTION,
                                                     INDEX,
                                                     STANDARD_VARIANCE,
                                                     AZIMUTHAL_SCALE,
                                                     TILT_RADIANS};
    constexpr StaticArray<float64, DIRECTIONAL_ORDERS> TILT_SCALE{{-2, 1, 4}};
    constexpr StaticArray<float64, DIRECTIONAL_ORDERS> VARIANCE_SCALE{{1, 0.25, 4}};
    for (const float32 viewSine : {0.0F, GRAZING_VIEW_SINE})
    {
        const float64 theta = std::asin(float64(viewSine));
        const float64 refracted =
            std::asin(float64(OFFSET) * math::Cos(theta) /
                      math::Sqrt(float64(INDEX) * float64(INDEX) - float64(viewSine) * float64(viewSine)));
        const math::Vector3 viewTangent = MakeFiberDirection(viewSine, float32(CAMERA_AZIMUTH));
        for (usize order = 0; order < DIRECTIONAL_ORDERS; ++order)
        {
            const float64 center = std::remainder(CAMERA_AZIMUTH - 2 * std::asin(float64(OFFSET)) +
                                                      float64(order) * (math::kPi + 2 * refracted),
                                                  math::kTau);
            const LongitudinalLobe lobe
            {
                .ViewRadians = theta + TILT_SCALE[order] * float64(TILT_RADIANS),
                .Variance = VARIANCE_SCALE[order] * float64(STANDARD_VARIANCE),
            };
            StaticArray<float32, SHAPE_SAMPLES> longitudinal;
            StaticArray<float64, SHAPE_SAMPLES> scalarLongitudinal;
            StaticArray<float32, SHAPE_SAMPLES> azimuthal;
            for (usize i = 0; i < SHAPE_SAMPLES; ++i)
            {
                const float64 incident = FIRST_ELEVATION + float64(i) * ELEVATION_STEP;
                const float32 incidentSine = static_cast<float32>(math::Sin(incident));
                const float64 phi = center - math::kPi + (float64(i) + 0.5) * AZIMUTH_STEP;
                scalarLongitudinal[i] = IntegrateLongitudinalProfile(incident, lobe);
                longitudinal[i] = fiber::EvaluateReferenceFiber(parameters,
                                                                OFFSET,
                                                                viewTangent,
                                                                MakeFiberDirection(incidentSine, float32(center)))
                                      .Lobes[order]
                                      .X;
                azimuthal[i] =
                    fiber::EvaluateReferenceFiber(parameters, OFFSET, viewTangent, MakeFiberDirection(0, float32(phi)))
                        .Lobes[order]
                        .X;
            }
            const AngularProfile shape = MeasureAngularProfile(longitudinal, FIRST_ELEVATION, ELEVATION_STEP);
            const AngularProfile expected = MeasureAngularProfile(scalarLongitudinal, FIRST_ELEVATION, ELEVATION_STEP);
            const AngularProfile azimuthShape =
                MeasureAngularProfile(azimuthal, center - math::kPi + 0.5 * AZIMUTH_STEP, AZIMUTH_STEP);
            const float64 azimuthWidth = 4 * float64(AZIMUTHAL_SCALE) * std::acosh(math::Sqrt(2.0));
            const usize middle = SHAPE_SAMPLES / 2;
            REQUIRE(longitudinal[middle] > 0);
            REQUIRE(scalarLongitudinal[middle] > 0);
            const float64 scale = float64(longitudinal[middle]) / scalarLongitudinal[middle];
            CAPTURE(viewSine,
                    order,
                    shape.PeakRadians,
                    shape.WidthRadians,
                    azimuthShape.PeakRadians,
                    azimuthShape.WidthRadians);
            CHECK(math::Abs(shape.PeakRadians - expected.PeakRadians) <= ELEVATION_STEP);
            CHECK(math::Abs(shape.WidthRadians - expected.WidthRadians) <= 2 * ELEVATION_STEP);
            CHECK(math::Abs(azimuthShape.PeakRadians - center) <= AZIMUTH_STEP);
            CHECK(math::Abs(azimuthShape.WidthRadians - azimuthWidth) <= 2 * AZIMUTH_STEP);
            const float64 expectedPeak = IntegrateLongitudinalProfile(expected.PeakRadians, lobe);
            for (usize i = 0; i < SHAPE_SAMPLES; ++i)
            {
                CHECK(math::Abs(float64(longitudinal[i]) / scale - scalarLongitudinal[i]) <=
                      RELATIVE_SHAPE_TOLERANCE * expectedPeak);
            }
        }
    }
}

TEST_CASE("Reference fiber absorption affects internal orders and sample weight", "[renderer][reference-fiber]")
{
    const fiber::ReferenceFiberParameters clear{{}, INDEX, STANDARD_VARIANCE, AZIMUTHAL_SCALE, TILT_RADIANS};
    constexpr math::Vector3 ABSORPTION{0.45F, 0.9F, 1.3F};
    fiber::ReferenceFiberParameters absorbing = clear;
    absorbing.Absorption = ABSORPTION;
    const math::Vector3 viewTangent = MakeFiberDirection(NORMAL_VIEW_SINE, 0);
    const math::Vector3 lightTangent = MakeFiberDirection(-NORMAL_VIEW_SINE, 0);
    const fiber::ReferenceFiberEvaluation unfiltered =
        fiber::EvaluateReferenceFiber(clear, OFFSET, viewTangent, lightTangent);
    const fiber::ReferenceFiberEvaluation filtered =
        fiber::EvaluateReferenceFiber(absorbing, OFFSET, viewTangent, lightTangent);
    const float32 transmission =
        filtered.Lobes[LUDUS_FIBER_TRANSMISSION].X / unfiltered.Lobes[LUDUS_FIBER_TRANSMISSION].X;
    const float32 internal =
        filtered.Lobes[LUDUS_FIBER_INTERNAL_REFLECTION].X / unfiltered.Lobes[LUDUS_FIBER_INTERNAL_REFLECTION].X;
    CHECK(filtered.Lobes[LUDUS_FIBER_REFLECTION] == unfiltered.Lobes[LUDUS_FIBER_REFLECTION]);
    CHECK(transmission > internal);
    CHECK(internal > 0);

    constexpr float32 QUANTILE = 0.173F;
    constexpr float32 ABSOLUTE_TOLERANCE = 1e-5F;
    for (const float32 selector : {0.0F, 0.25F, 0.5F, 0.75F})
    {
        const fiber::ReferenceFiberSample sample =
            fiber::SampleReferenceFiber(absorbing, OFFSET, viewTangent, {selector, QUANTILE, 0.5F, QUANTILE});
        REQUIRE(math::IsFinite(sample.Weight) == true);
        REQUIRE(sample.Pdf > 0);
        const fiber::ReferenceFiberEvaluation evaluation =
            fiber::EvaluateReferenceFiber(absorbing, OFFSET, viewTangent, sample.DirectionTangent);
        CHECK(sample.Pdf == evaluation.Pdf);
        CHECK(math::Length(sample.Weight * sample.Pdf - evaluation.Value) < ABSOLUTE_TOLERANCE);
    }
}

TEST_CASE("Compact reference strand queries agree with the scalar curved oracle",
          "[renderer][reference-fiber][strand-intersection]")
{
    namespace strand = ludus::graphics::renderer::strand_intersection_fixture;
    for (const strand::StrandProbe& probe : strand::PROBES)
    {
        fiber::ReferenceStrandHit hit;
        const fiber::ReferenceStrandIntersection status = fiber::IntersectReferenceStrand(probe.Span, probe.Ray, hit);
        strand::CheckStrandProbe(probe, hit, status);
    }
}

TEST_CASE("Compact strand BVH publishes only an admitted replacement", "[renderer][reference-fiber][strand-bvh]")
{
    namespace strand = ludus::graphics::renderer::strand_intersection_fixture;
    namespace rhi = ludus::graphics::rhi;
    constexpr usize STRAIGHT_PROBE = 1;
    constexpr usize SPAN_COUNT = 8;
    constexpr float32 TRANSLATION_WORLD = 0.25F;
    constexpr usize BUDGET = usize{1} << 20;
    const strand::StrandProbe& probe = strand::PROBES[STRAIGHT_PROBE];
    StaticArray<fiber::ReferenceStrandSpan, SPAN_COUNT> spans;
    for (usize i = 0; i < spans.GetSize(); ++i)
    {
        spans[i] = probe.Span;
        spans[i].Strand += static_cast<uint32>(i);
        for (math::Vector3& controlWorld : spans[i].CurveWorld.Control)
        {
            controlWorld.Z += TRANSLATION_WORLD * static_cast<float32>(i);
        }
    }
    fiber::ReferenceStrandScene active;
    REQUIRE(fiber::BuildReferenceStrandScene({spans.GetData(), spans.GetSize()}, BUDGET, active) ==
            rhi::RasterStatus::Ready);
    REQUIRE(active.Nodes.GetSize() > 1);
    REQUIRE(active.ResidentBytes < active.PeakBuildBytes);
    const fiber::ReferenceStrandSpan* accepted = active.Spans.GetData();
    CHECK(fiber::BuildReferenceStrandScene({spans.GetData(), spans.GetSize()}, active.PeakBuildBytes, active) ==
          rhi::RasterStatus::CapacityExceeded);
    REQUIRE(active.Spans.GetData() == accepted);
    spans[0].StartRadiusWorld = 0;
    CHECK(fiber::BuildReferenceStrandScene({spans.GetData(), spans.GetSize()}, BUDGET, active) ==
          rhi::RasterStatus::InvalidDescription);
    REQUIRE(active.Spans.GetData() == accepted);
    fiber::ReferenceStrandHit hit;
    const fiber::ReferenceStrandIntersection status = fiber::TraceReferenceStrandScene(active, probe.Ray, hit);
    strand::CheckStrandProbe(probe, hit, status);
    CHECK(hit.Primitive == 0);
    fiber::ReferenceStrandRay clipped = probe.Ray;
    clipped.MinimumDistanceWorld = probe.Expected.DistanceWorld + TRANSLATION_WORLD * 0.75F;
    REQUIRE(fiber::TraceReferenceStrandScene(active, clipped, hit) == fiber::ReferenceStrandIntersection::Hit);
    CHECK(hit.Primitive == 1);
    CHECK(hit.Strand == probe.Expected.Strand + 1);
}
