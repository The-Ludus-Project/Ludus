// Scalar helpers: constants, conversion, lerp endpoints/extrapolation,
// smoothstep, NearlyEqual edge cases, exponential approach.

#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>

using namespace ludus::foundation::math;

TEST_CASE("Angle conversion round-trips", "[math][scalar]")
{
    REQUIRE(std::fabs(DegreesToRadians(180.0f) - kPiF) < 1e-5f);
    REQUIRE(std::fabs(RadiansToDegrees(kPiF) - 180.0f) < 1e-3f);
    REQUIRE(std::fabs(DegreesToRadians(90.0) - kHalfPi) < 1e-12);
}

TEST_CASE("Lerp preserves endpoints and extrapolates", "[math][scalar]")
{
    REQUIRE(Lerp(2.0f, 5.0f, 0.0f) == 2.0f);
    REQUIRE(Lerp(2.0f, 5.0f, 1.0f) == 5.0f);
    REQUIRE(Lerp(0.0f, 10.0f, 0.5f) == 5.0f);
    REQUIRE(Lerp(0.0f, 10.0f, 2.0f) == 20.0f); // extrapolation
}

TEST_CASE("SmoothStep01 clamps and is symmetric", "[math][scalar]")
{
    REQUIRE(SmoothStep01(-1.0f) == 0.0f);
    REQUIRE(SmoothStep01(2.0f) == 1.0f);
    REQUIRE(std::fabs(SmoothStep01(0.5f) - 0.5f) < 1e-6f);
    REQUIRE(std::isnan(SmoothStep01(std::numeric_limits<float>::quiet_NaN())));
}

TEST_CASE("TrySmoothStep ranged rejects bad bounds", "[math][scalar]")
{
    float out = -1.0f;
    REQUIRE(TrySmoothStep(0.0f, 1.0f, 0.5f, out) == MathStatus::Success);
    REQUIRE(std::fabs(out - 0.5f) < 1e-6f);
    const float keep = 42.0f;
    float v = keep;
    REQUIRE(TrySmoothStep(1.0f, 1.0f, 0.5f, v) == MathStatus::InvalidArgument); // equal
    REQUIRE(v == keep);
    REQUIRE(TrySmoothStep(2.0f, 1.0f, 0.5f, v) == MathStatus::InvalidArgument); // reversed
    REQUIRE(v == keep);
}

namespace
{
template <typename ScalarType>
void CheckSmoothStepRange()
{
    constexpr ScalarType HIGH = std::numeric_limits<ScalarType>::max();
    constexpr ScalarType HALF = ScalarType{0.5};
    constexpr ScalarType LOW = -HIGH;
    constexpr ScalarType ZERO = ScalarType{0};
    constexpr ScalarType ONE = ScalarType{1};
    ScalarType result = ZERO;
    CHECK(TrySmoothStep(LOW, HIGH, LOW, result) == MathStatus::Success);
    CHECK(result == ZERO);
    CHECK(TrySmoothStep(LOW, HIGH, ZERO, result) == MathStatus::Success);
    CHECK(result == HALF);
    CHECK(TrySmoothStep(LOW, HIGH, HIGH, result) == MathStatus::Success);
    CHECK(result == ONE);

    // The normalized position of zero on [-max/2, max] is one third.
    CHECK(TrySmoothStep(LOW * HALF, HIGH, ZERO, result) == MathStatus::Success);
    CHECK(std::fabs(result - ScalarType{7} / ScalarType{27}) <= std::numeric_limits<ScalarType>::epsilon());
    CHECK(TrySmoothStep(LOW * HALF, HIGH, LOW, result) == MathStatus::Success);
    CHECK(result == ZERO);
    CHECK(TrySmoothStep(LOW, HIGH * HALF, HIGH, result) == MathStatus::Success);
    CHECK(result == ONE);

    constexpr ScalarType SMALL = std::numeric_limits<ScalarType>::min();
    CHECK(TrySmoothStep(-SMALL, SMALL, ZERO, result) == MathStatus::Success);
    CHECK(result == HALF);
    CHECK(TrySmoothStep(ZERO, ONE, std::numeric_limits<ScalarType>::infinity(), result) == MathStatus::NonFiniteInput);
    CHECK(result == HALF);
    CHECK(TrySmoothStep(HIGH, LOW, ZERO, result) == MathStatus::InvalidArgument);
    CHECK(result == HALF);
}
} // namespace

TEST_CASE("TrySmoothStep preserves the Hermite curve across finite extremes", "[math][scalar]")
{
    CheckSmoothStepRange<float>();
    CheckSmoothStepRange<double>();
}

TEST_CASE("NearlyEqual tolerance and infinity rules", "[math][scalar]")
{
    REQUIRE(NearlyEqual(1.0f, 1.0f + 1e-7f, 0.0f, 1e-5f));
    REQUIRE_FALSE(NearlyEqual(1.0f, 2.0f, 0.0f, 1e-5f));
    const float inf = std::numeric_limits<float>::infinity();
    REQUIRE_FALSE(NearlyEqual(inf, inf, 1.0f, 1.0f));    // infinities never nearly equal
    REQUIRE_FALSE(NearlyEqual(1.0f, 1.0f, -1.0f, 0.0f)); // negative tol -> false
    REQUIRE(NearlyEqual(1000.0f, 1000.1f, 0.0f, 1e-3f)); // relative tolerance
}

TEST_CASE("TryApproachExponential decay behaviour", "[math][scalar]")
{
    float out = 0.0f;
    REQUIRE(TryApproachExponential(1.0f, 5.0f, 0.0f, 0.1f, out) == MathStatus::Success);
    REQUIRE(out == 1.0f); // rate 0 -> no movement
    REQUIRE(TryApproachExponential(1.0f, 5.0f, 2.0f, 0.0f, out) == MathStatus::Success);
    REQUIRE(out == 1.0f); // dt 0 -> no movement
    REQUIRE(TryApproachExponential(0.0f, 10.0f, 1e6f, 1.0f, out) == MathStatus::Success);
    REQUIRE(std::fabs(out - 10.0f) < 1e-3f); // huge rate saturates to target
    const float keep = 7.0f;
    float v = keep;
    REQUIRE(TryApproachExponential(1.0f, 5.0f, -1.0f, 0.1f, v) == MathStatus::InvalidArgument);
    REQUIRE(v == keep);
}

TEST_CASE("Double scalar exponential and rounding preserve mathematical direction", "[math][scalar]")
{
    CHECK(Log2(8.0) == 3.0);
    CHECK(Log2(0.125) == -3.0);
    CHECK(Exp2(-4.0) == 0.0625);
    CHECK(std::abs(Exp2(Log2(6400.0)) - 6400.0) < 1e-9);
    CHECK(IsNaN(Log2(-1.0)) == true);
    CHECK(Exp(0.0) == 1.0);
    CHECK(std::abs(Exp(-1.0) - 0.36787944117144233) < 1e-15);
    CHECK(Floor(-1.25) == -2.0);
    CHECK(Ceil(-1.25) == -1.0);
    CHECK(Floor(1.25) == 1.0);
    CHECK(Ceil(1.25) == 2.0);
}

TEST_CASE("sRGB transfer and FP32 predecessor honor their bounded domains", "[math][color]")
{
    using ludus::foundation::float32;
    CHECK(DecodeSrgb(0) == 0);
    CHECK(DecodeSrgb(1) == 1);
    CHECK(Abs(DecodeSrgb(.04045F) - .0031308F) < 1e-7F);
    for (ludus::foundation::usize i = 0; i <= 255; ++i)
    {
        const float32 channel = float32(i) / 255;
        CHECK(DecodeSrgb(channel) >= 0);
        CHECK(DecodeSrgb(channel) <= 1);
        CHECK(Abs(EncodeSrgb(DecodeSrgb(channel)) - channel) < 2e-7F);
    }
    CHECK_FALSE(IsFinite(DecodeSrgb(-.1F)));
    CHECK_FALSE(IsFinite(EncodeSrgb(1.1F)));
    CHECK(NextFloatDown(1) < 1);
    CHECK(NextFloatDown(0) < 0);
}

TEST_CASE("Standard normal quantile inverts the normal CDF across both tails", "[math][scalar]")
{
    using ludus::foundation::float32;
    using ludus::foundation::float64;
    CHECK(ComputeStandardNormalQuantile(0.5) == 0.0);
    CHECK(std::abs(ComputeStandardNormalQuantile(0.975) - 1.959963984540054) < 1e-14);
    CHECK(std::abs(ComputeStandardNormalQuantile(0.025) + 1.959963984540054) < 1e-14);
    // Each branch of AS241: the central region, the intermediate tail and the far tail beyond sqrt(-log p) = 5.
    for (const float64 probability : {1e-300, 1e-100, 1e-20, 1e-12, 1e-6, 1e-3, .02, .1, .3, .45, .5, .55, .8, .99})
    {
        INFO("probability " << probability);
        const float64 x = ComputeStandardNormalQuantile(probability);
        REQUIRE(IsFinite(x) == true);
        // Phi(x) = erfc(-x / sqrt(2)) / 2 keeps full relative precision in the lower tail. A relative error e in x
        // becomes about x^2 e in Phi, which is 1.4e3 e at 1e-300.
        const float64 recovered = .5 * std::erfc(-x / std::sqrt(2.0));
        CHECK(std::abs(recovered - probability) <= 1e-12 * probability);
    }
    // Symmetry about the median, at probabilities whose complements are exact in float64.
    for (const float64 probability : {.5 - .0625, .25, .125, 1.0 / 1024, 1.0 / 1048576, 1.0 / 1099511627776.0})
    {
        INFO("probability " << probability);
        CHECK(std::abs(ComputeStandardNormalQuantile(1 - probability) + ComputeStandardNormalQuantile(probability)) <=
              1e-14);
    }
    // The float32 overload evaluates the same polynomials in float32, as the shader does.
    for (ludus::foundation::usize i = 1; i < 4096; ++i)
    {
        const float32 probability = static_cast<float32>(i) / 4096;
        const float64 expected = ComputeStandardNormalQuantile(static_cast<float64>(probability));
        CHECK(std::abs(static_cast<float64>(ComputeStandardNormalQuantile(probability)) - expected) <=
              1e-6 * (1 + std::abs(expected)));
    }
    CHECK(std::abs(ComputeStandardNormalQuantile(std::numeric_limits<float32>::min()) + 13.0F) < .1F);
    for (const float64 outside : {0.0, 1.0, -.25, 1.25, std::numeric_limits<float64>::quiet_NaN()})
    {
        CHECK(IsNaN(ComputeStandardNormalQuantile(outside)) == true);
        CHECK(IsNaN(ComputeStandardNormalQuantile(static_cast<float32>(outside))) == true);
    }
}

TEST_CASE("Error function preserves symmetry, bounds and IEEE endpoint values", "[math][scalar]")
{
    using ludus::foundation::float32;
    using ludus::foundation::float64;
    using ludus::foundation::int32;
    REQUIRE(ComputeErrorFunction(float32{0}) == 0);
    REQUIRE(std::signbit(ComputeErrorFunction(float32{-0.0})) == true);
    REQUIRE(Abs(ComputeErrorFunction(float64{1}) - 0.84270079294971486934) < 1e-15);
    float64 previous = 0;
    for (int32 i = 1; i <= 1000; ++i)
    {
        const float64 x = static_cast<float64>(i) / 100;
        const float64 value = ComputeErrorFunction(x);
        REQUIRE(value >= previous);
        REQUIRE(value <= 1);
        REQUIRE(ComputeErrorFunction(-x) == -value);
        previous = value;
    }
    REQUIRE(ComputeErrorFunction(std::numeric_limits<float64>::infinity()) == 1);
    REQUIRE(ComputeErrorFunction(-std::numeric_limits<float64>::infinity()) == -1);
    REQUIRE(std::isnan(ComputeErrorFunction(std::numeric_limits<float64>::quiet_NaN())) == true);
}

TEST_CASE("Binary32 conversion rejects range overflow before narrowing and preserves outputs", "[math][scalar]")
{
    using ludus::foundation::float32;
    using ludus::foundation::float64;
    float32 value = 1;
    CHECK(TryConvertToFloat32(std::numeric_limits<float64>::max(), value) == false);
    CHECK(value == 1);
    CHECK(TryConvertToFloat32(std::numeric_limits<float64>::infinity(), value) == false);
    CHECK(TryConvertToFloat32(std::numeric_limits<float64>::quiet_NaN(), value) == false);
    const float64 maximum = static_cast<float64>(std::numeric_limits<float32>::max());
    CHECK(TryConvertToFloat32(maximum, value) == true);
    CHECK(value == std::numeric_limits<float32>::max());
    CHECK(TryConvertToFloat32(-maximum, value) == true);
    CHECK(value == -std::numeric_limits<float32>::max());
    CHECK(TryConvertToFloat32(float64{-0.0}, value) == true);
    CHECK(std::signbit(value) == true);
}
