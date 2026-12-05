#include "../src/internal/wave_sampling.h"
#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/random.hpp>
#include <ludus/foundation/math/scalar.hpp>

// Independent checks of wave-aware light-point sampling (Steinberg and Pharr, "Wave Tracing", Section 5.2.1). The
// references integrate by composite Simpson quadrature and draw by a separate random stream; they share no series or
// divided differences with the production normalization.
namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace internal = ludus::graphics::renderer::internal;
using ludus::graphics::renderer::WaveField;

/// Simpson panels of the one-dimensional reference integral of the characteristic function.
constexpr uint32 CHARACTERISTIC_PANELS = 20000;
constexpr float64 CHARACTERISTIC_TOLERANCE = 1e-10;
/// Below this |alpha| the reference uses the inner integral's series.
constexpr float64 SMALL_ALPHA = 1e-3;
/// Midpoint grid of the triangle quadrature, per barycentric axis.
constexpr uint32 TRIANGLE_GRID = 600;
constexpr float64 TRIANGLE_TOLERANCE = 2e-4;
constexpr float64 DESIGN_WAVELENGTH_WORLD = 0.005;
constexpr uint32 HISTOGRAM_SAMPLES = 400000;
/// Histogram bins along each barycentric axis.
constexpr uint32 HISTOGRAM_BINS = 4;
constexpr usize HISTOGRAM_CELLS = usize{HISTOGRAM_BINS} * HISTOGRAM_BINS;
/// Relative tolerance of a bin's count: about five standard deviations of the smallest expected bin.
constexpr float64 HISTOGRAM_TOLERANCE = 0.03;
constexpr uint64 HISTOGRAM_SEED = 0x2280;
constexpr float64 THIRD = 1.0 / 3;
constexpr float64 TWELFTH = 1.0 / 12;
constexpr float64 SIMPSON_EDGE_WEIGHT = 1.0;
constexpr float64 SIMPSON_ODD_WEIGHT = 4.0;
constexpr float64 SIMPSON_EVEN_WEIGHT = 2.0;
constexpr float64 SIMPSON_SCALE = 1.0 / 3;

WaveField MakePhase(float64 phase)
{
    return {math::Cos(phase), math::Sin(phase)};
}
WaveField Multiply(WaveField first, WaveField second)
{
    return {first.Real * second.Real - first.Imaginary * second.Imaginary,
            first.Real * second.Imaginary + first.Imaginary * second.Real};
}
float64 GetPower(WaveField field)
{
    return field.Real * field.Real + field.Imaginary * field.Imaginary;
}
/// Mean over the unit simplex of exp(i (alpha u + beta v)): 2 int_0^1 exp(i beta v) int_0^(1-v) exp(i alpha u) du dv,
/// the inner integral in closed form and the outer by Simpson's rule.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the mean is symmetric in alpha and beta.
WaveField IntegrateCharacteristic(float64 alpha, float64 beta)
{
    WaveField sum{};
    const float64 step = 1.0 / CHARACTERISTIC_PANELS;
    for (uint32 index = 0; index <= CHARACTERISTIC_PANELS; ++index)
    {
        const float64 v = static_cast<float64>(index) * step;
        const float64 length = 1 - v;
        WaveField inner{};
        if (math::Abs(alpha) < SMALL_ALPHA)
        {
            // length + i alpha length^2 / 2 - alpha^2 length^3 / 6 - i alpha^3 length^4 / 24.
            constexpr float64 SIXTH = 1.0 / 6;
            constexpr float64 TWENTY_FOURTH = 1.0 / 24;
            inner = {length - alpha * alpha * length * length * length * SIXTH,
                     alpha * length * length * 0.5 -
                         alpha * alpha * alpha * length * length * length * length * TWENTY_FOURTH};
        }
        else
        {
            // (exp(i alpha length) - 1) / (i alpha).
            inner = {math::Sin(alpha * length) / alpha, (1 - math::Cos(alpha * length)) / alpha};
        }
        const WaveField value = Multiply(MakePhase(beta * v), inner);
        float64 weight = SIMPSON_EVEN_WEIGHT;
        if (index == 0 || index == CHARACTERISTIC_PANELS)
        {
            weight = SIMPSON_EDGE_WEIGHT;
        }
        else if (index % 2 == 1)
        {
            weight = SIMPSON_ODD_WEIGHT;
        }
        sum = {sum.Real + weight * value.Real, sum.Imaginary + weight * value.Imaginary};
    }
    const float64 scale = 2 * step * SIMPSON_SCALE;
    return {sum.Real * scale, sum.Imaginary * scale};
}
bool AreFieldsClose(WaveField first, WaveField second, float64 tolerance)
{
    return math::Abs(first.Real - second.Real) <= tolerance &&
           math::Abs(first.Imaginary - second.Imaginary) <= tolerance;
}
/// Mean over the triangle of `value(b1, b2)` by a midpoint rule on TRIANGLE_GRID^2 congruent sub-triangles.
template <typename Function>
float64 IntegrateTriangle(Function value)
{
    const float64 step = 1.0 / TRIANGLE_GRID;
    float64 sum = 0;
    uint32 count = 0;
    for (uint32 i = 0; i < TRIANGLE_GRID; ++i)
    {
        for (uint32 j = 0; i + j < TRIANGLE_GRID; ++j)
        {
            // The upright sub-triangle's centroid, then the inverted one's when it exists.
            sum += value((static_cast<float64>(i) + THIRD) * step, (static_cast<float64>(j) + THIRD) * step);
            ++count;
            if (i + j + 1 < TRIANGLE_GRID)
            {
                sum +=
                    value((static_cast<float64>(i) + 2 * THIRD) * step, (static_cast<float64>(j) + 2 * THIRD) * step);
                ++count;
            }
        }
    }
    return sum / static_cast<float64>(count);
}
/// The ballistic term and two slit-edge terms of a light segment through a double slit, for a 4 cm emitter triangle
/// whose phases span several radians.
internal::WaveSamplingTerms MakeDoubleSlitTerms()
{
    internal::WaveSamplingTerms terms;
    internal::AddWaveSamplingTerm(terms, {1, 0}, math::Vector3d{0.03, 0, -1});
    internal::AddWaveSamplingTerm(terms, {0.35, -0.2}, math::Vector3d{0.12, 0, 0});
    internal::AddWaveSamplingTerm(terms, {-0.15, 0.3}, math::Vector3d{-0.08, 0, 0});
    return terms;
}
constexpr math::Vector3d CORNER0_WORLD{-0.02, -0.02, 0.5};
constexpr math::Vector3d CORNER1_WORLD{0.02, -0.02, 0.5};
constexpr math::Vector3d CORNER2_WORLD{0, 0.02, 0.48};
} // namespace

TEST_CASE("The triangle characteristic function matches quadrature", "[wave-sampling]")
{
    constexpr StaticArray<float64, 2> SMALL{0.0, 1e-9};
    for (float64 alpha : SMALL)
    {
        for (float64 beta : SMALL)
        {
            CHECK(AreFieldsClose(internal::EvaluateWaveTriangleCharacteristic(alpha, beta), {1, 0}, 1e-9));
        }
    }
    struct Arguments final
    {
        float64 Alpha = 0;
        float64 Beta = 0;
    };
    // Coincident, near-coincident and well-separated phases on both sides of the series spread, with negative values.
    constexpr StaticArray<Arguments, 12> ARGUMENTS{{
        {0.3, 0.3},
        {1.0, -0.9},
        {1.9999, 0},
        {2.0001, 0},
        {-2.5, 2.5},
        {5.0, 5.0 + 1e-7},
        {7.0, -3.0},
        {0.01, 40.0},
        {-60.0, 25.0},
        {150.0, 149.5},
        {-200.0, 0.002},
        {3.0, 2.9999999},
    }};
    for (const Arguments& arguments : ARGUMENTS)
    {
        const WaveField evaluated = internal::EvaluateWaveTriangleCharacteristic(arguments.Alpha, arguments.Beta);
        const WaveField reference = IntegrateCharacteristic(arguments.Alpha, arguments.Beta);
        INFO("alpha " << arguments.Alpha << " beta " << arguments.Beta);
        CHECK(AreFieldsClose(evaluated, reference, CHARACTERISTIC_TOLERANCE));
        // Symmetric in its two arguments.
        CHECK(AreFieldsClose(evaluated,
                             internal::EvaluateWaveTriangleCharacteristic(arguments.Beta, arguments.Alpha),
                             1e-13));
    }
    // Second-order expansion: 1 + i (alpha + beta) / 3 - (alpha^2 + alpha beta + beta^2) / 12, whose third-order
    // remainder is below 1e-12 here.
    constexpr float64 ALPHA = 2e-4;
    constexpr float64 BETA = -3e-4;
    const WaveField small = internal::EvaluateWaveTriangleCharacteristic(ALPHA, BETA);
    CHECK(AreFieldsClose(small,
                         {1 - (ALPHA * ALPHA + ALPHA * BETA + BETA * BETA) * TWELFTH, (ALPHA + BETA) * THIRD},
                         1e-12));
}

TEST_CASE("Wave sampling terms keep the strongest contributions", "[wave-sampling]")
{
    internal::WaveSamplingTerms terms;
    internal::AddWaveSamplingTerm(terms, {}, math::Vector3d{1, 0, 0});
    internal::AddWaveSamplingTerm(terms, {math::kPi, 0}, math::Vector3d{0, 0, __builtin_nan("")});
    CHECK(terms.Count == 0);
    for (uint32 index = 0; index < internal::WAVE_SAMPLING_TERMS; ++index)
    {
        internal::AddWaveSamplingTerm(terms,
                                      {0.1 * static_cast<float64>(index + 1), 0},
                                      math::Vector3d{static_cast<float64>(index), 0, 0});
    }
    REQUIRE(terms.Count == internal::WAVE_SAMPLING_TERMS);
    // A weaker term is dropped; a stronger one replaces the weakest (the first).
    internal::AddWaveSamplingTerm(terms, {0.05, 0}, math::Vector3d{-1, 0, 0});
    CHECK(terms.Terms[0].PointWorld.X == 0);
    internal::AddWaveSamplingTerm(terms, {0, -2}, math::Vector3d{-2, 0, 0});
    CHECK(terms.Count == internal::WAVE_SAMPLING_TERMS);
    CHECK(terms.Terms[0].PointWorld.X == -2);
    // A tie with the new weakest keeps the earlier term.
    internal::AddWaveSamplingTerm(terms, {0.2, 0}, math::Vector3d{-3, 0, 0});
    CHECK(terms.Terms[1].PointWorld.X == 1);
}

TEST_CASE("A wave sampling model's acceptance and density are normalized", "[wave-sampling]")
{
    const internal::WaveSamplingTerms terms = MakeDoubleSlitTerms();
    const internal::WaveSamplingModel model =
        internal::MakeWaveSamplingModel(terms, CORNER0_WORLD, CORNER1_WORLD, CORNER2_WORLD, DESIGN_WAVELENGTH_WORLD);
    REQUIRE(model.IsRejecting);
    REQUIRE(model.Count == 3);
    CHECK(model.Bound == (1.0 + math::Sqrt(0.35 * 0.35 + 0.2 * 0.2) + math::Sqrt(0.15 * 0.15 + 0.3 * 0.3)) *
                             (1.0 + math::Sqrt(0.35 * 0.35 + 0.2 * 0.2) + math::Sqrt(0.15 * 0.15 + 0.3 * 0.3)));
    // The model's exact field at a source point: the sum of each term's field times its path-length phase change.
    const float64 wavenumber = 2 * math::kPi / DESIGN_WAVELENGTH_WORLD;
    const math::Vector3d centroidWorld = (CORNER0_WORLD + CORNER1_WORLD + CORNER2_WORLD) * THIRD;
    float64 lowest = 1;
    float64 highest = 0;
    const float64 mean = IntegrateTriangle([&](float64 b1, float64 b2) {
        const math::Vector3d sourceWorld = CORNER0_WORLD * (1 - b1 - b2) + CORNER1_WORLD * b1 + CORNER2_WORLD * b2;
        WaveField field{};
        for (uint32 index = 0; index < terms.Count; ++index)
        {
            const math::Vector3d offsetWorld = terms.Terms[index].PointWorld - centroidWorld;
            const math::Vector3d directionWorld = offsetWorld * (1 / math::Sqrt(math::Dot(offsetWorld, offsetWorld)));
            const WaveField term =
                Multiply(terms.Terms[index].Field,
                         MakePhase(wavenumber * math::Dot(directionWorld, sourceWorld - centroidWorld)));
            field = {field.Real + term.Real, field.Imaginary + term.Imaginary};
        }
        const float64 acceptance = internal::EvaluateWaveSamplingAcceptance(model, b1, b2);
        CHECK(math::Abs(acceptance - GetPower(field) / model.Bound) < 1e-12);
        lowest = math::Min(lowest, acceptance);
        highest = math::Max(highest, acceptance);
        return acceptance;
    });
    // The phases span enough of the triangle that the acceptance varies strongly.
    CHECK(lowest < 0.2);
    CHECK(highest > 0.8);
    CHECK(math::Abs(model.Acceptance - mean) < TRIANGLE_TOLERANCE);
    const float64 densityMean = IntegrateTriangle(
        [&](float64 b1, float64 b2) { return internal::EvaluateWaveSamplingDensityRatio(model, b1, b2); });
    CHECK(math::Abs(densityMean - 1) < TRIANGLE_TOLERANCE);
}

TEST_CASE("Wave sampling draws light points with their declared density", "[wave-sampling]")
{
    const internal::WaveSamplingModel model = internal::MakeWaveSamplingModel(MakeDoubleSlitTerms(),
                                                                              CORNER0_WORLD,
                                                                              CORNER1_WORLD,
                                                                              CORNER2_WORLD,
                                                                              DESIGN_WAVELENGTH_WORLD);
    REQUIRE(model.IsRejecting);
    // Bins over the first barycentric coordinate and the second, as a fraction of the remaining length.
    StaticArray<float64, HISTOGRAM_CELLS> counts{};
    math::RandomStream random;
    REQUIRE(random.TryReseed(HISTOGRAM_SEED, 0));
    // Mean of f / p for f(b1, b2) = b1: unbiased for f's mean over the triangle, 1/3.
    float64 estimate = 0;
    for (uint32 sample = 0; sample < HISTOGRAM_SAMPLES; ++sample)
    {
        internal::WaveSamplingDraws draws;
        for (float64& draw : draws.Draws)
        {
            draw = static_cast<float64>(random.NextFloat01());
        }
        const internal::WaveSamplingPoint classical =
            internal::SampleWaveTriangleBarycentric(static_cast<float64>(random.NextFloat01()),
                                                    static_cast<float64>(random.NextFloat01()));
        const internal::WaveSamplingPoint point = internal::SampleWaveSamplingPoint(model, classical, draws);
        estimate += point.B1 / internal::EvaluateWaveSamplingDensityRatio(model, point.B1, point.B2);
        const uint32 first = math::Min(static_cast<uint32>(point.B1 * HISTOGRAM_BINS), HISTOGRAM_BINS - 1);
        const float64 remaining = 1 - point.B1;
        const float64 fraction = remaining > 0 ? point.B2 / remaining : 0;
        const uint32 second = math::Min(static_cast<uint32>(fraction * HISTOGRAM_BINS), HISTOGRAM_BINS - 1);
        counts[first * HISTOGRAM_BINS + second] += 1;
    }
    CHECK(math::Abs(estimate / HISTOGRAM_SAMPLES - THIRD) < 0.005);
    for (uint32 first = 0; first < HISTOGRAM_BINS; ++first)
    {
        for (uint32 second = 0; second < HISTOGRAM_BINS; ++second)
        {
            const float64 expected = IntegrateTriangle([&](float64 b1, float64 b2) {
                const uint32 binFirst = math::Min(static_cast<uint32>(b1 * HISTOGRAM_BINS), HISTOGRAM_BINS - 1);
                const uint32 binSecond =
                    math::Min(static_cast<uint32>(b2 / (1 - b1) * HISTOGRAM_BINS), HISTOGRAM_BINS - 1);
                return binFirst == first && binSecond == second
                           ? internal::EvaluateWaveSamplingDensityRatio(model, b1, b2)
                           : 0.0;
            });
            INFO("bin " << first << ", " << second);
            CHECK(math::Abs(counts[first * HISTOGRAM_BINS + second] / HISTOGRAM_SAMPLES - expected) <
                  HISTOGRAM_TOLERANCE * expected + 1e-3);
        }
    }
}

TEST_CASE("A wave sampling model with one term keeps the classical point", "[wave-sampling]")
{
    internal::WaveSamplingTerms terms;
    internal::AddWaveSamplingTerm(terms, {0.7, 0.1}, math::Vector3d{0, 0, -1});
    const internal::WaveSamplingModel model =
        internal::MakeWaveSamplingModel(terms, CORNER0_WORLD, CORNER1_WORLD, CORNER2_WORLD, DESIGN_WAVELENGTH_WORLD);
    CHECK(model.IsRejecting == false);
    internal::WaveSamplingDraws draws;
    const internal::WaveSamplingPoint point = internal::SampleWaveSamplingPoint(model, {0.25, 0.5}, draws);
    CHECK(point.B1 == 0.25);
    CHECK(point.B2 == 0.5);
    CHECK(internal::EvaluateWaveSamplingDensityRatio(model, 0.25, 0.5) == 1);
    const internal::WaveSamplingModel invalid =
        internal::MakeWaveSamplingModel(MakeDoubleSlitTerms(), CORNER0_WORLD, CORNER1_WORLD, CORNER2_WORLD, 0.0);
    CHECK(invalid.IsRejecting == false);
}
