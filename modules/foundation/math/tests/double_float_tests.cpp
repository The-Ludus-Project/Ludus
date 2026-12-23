#include <ludus/foundation/math/double_float.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <cmath>
#include <cstdint>
#include <limits>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;

constexpr float64 UNIT_ROUNDOFF_F32 = 0x1.0p-24;
constexpr float64 DOUBLE_FLOAT_ULP = UNIT_ROUNDOFF_F32 * UNIT_ROUNDOFF_F32; // 2^-48

[[nodiscard]] float64 ToFloat64(math::DoubleFloat value) noexcept
{
    return static_cast<float64>(value.High) + static_cast<float64>(value.Low);
}

[[nodiscard]] math::DoubleFloat SplitFloat64(float64 value) noexcept
{
    const float32 high = static_cast<float32>(value);
    const float32 low = static_cast<float32>(value - static_cast<float64>(high));
    return math::MakeDoubleFloat(high, low);
}

void CheckCanonical(math::DoubleFloat value)
{
    REQUIRE(math::IsFinite(value.High) == true);
    REQUIRE(math::IsFinite(value.Low) == true);
    if (value.High == 0.0F)
    {
        CHECK(value.Low == 0.0F);
        return;
    }
    const float32 ulp = std::abs(std::nextafter(value.High, std::numeric_limits<float32>::infinity()) - value.High);
    CHECK(std::abs(value.Low) <= 0.5F * ulp);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): expected value followed by ulp bound.
void CheckRelativeError(math::DoubleFloat actual, float64 expected, float64 maxDoubleFloatUlps)
{
    CheckCanonical(actual);
    const float64 error = math::Abs(ToFloat64(actual) - expected);
    const float64 scale = math::Max(math::Abs(expected), static_cast<float64>(std::numeric_limits<float32>::min()));
    // Note: relative error in u^2 = 2^-48 units (Joldes-Muller-Popescu 2017 convention).
    CHECK(error <= maxDoubleFloatUlps * DOUBLE_FLOAT_ULP * scale);
}
} // namespace

TEST_CASE("DoubleFloat construction, rounding, sign and comparison preserve canonical semantics",
          "[math][double-float]")
{
    const math::DoubleFloat exact = math::MakeDoubleFloat(3.5F);
    CHECK(exact.High == 3.5F);
    CHECK(exact.Low == 0.0F);
    CHECK(math::RoundDoubleFloatToFloat32(exact) == 3.5F);

    // Overlapping parts normalize into canonical non-overlapping form.
    const math::DoubleFloat normalized = math::MakeDoubleFloat(1.0F, 1.0F);
    CHECK(normalized.High == 2.0F);
    CHECK(normalized.Low == 0.0F);

    // Reversed order still normalizes cleanly.
    const math::DoubleFloat reversed = math::MakeDoubleFloat(0x1.0p-30F, 1.0F);
    CHECK(reversed.High == 1.0F);
    CHECK(reversed.Low == 0x1.0p-30F);
    CheckCanonical(reversed);

    // Zero low preserves exact high including infinities and signed zero.
    const float32 positiveInf = std::numeric_limits<float32>::infinity();
    const math::DoubleFloat infValue = math::MakeDoubleFloat(positiveInf, 0.0F);
    CHECK(infValue.High == positiveInf);
    CHECK(infValue.Low == 0.0F);

    // Negation and Abs preserve low term sign.
    const math::DoubleFloat negative = math::NegateDoubleFloat(reversed);
    CHECK(negative.High == -1.0F);
    CHECK(negative.Low == -0x1.0p-30F);
    CHECK(math::IsDoubleFloatEqual(math::ComputeDoubleFloatAbs(negative), reversed) == true);
    CHECK(math::IsDoubleFloatEqual(math::ComputeDoubleFloatAbs(reversed), reversed) == true);

    // Comparisons distinguish values agreeing in High and differing only in Low.
    const math::DoubleFloat slightlyHigher = math::MakeDoubleFloat(1.0F, 0x1.0p-29F);
    CHECK(math::IsDoubleFloatLess(reversed, slightlyHigher) == true);
    CHECK(math::IsDoubleFloatLessOrEqual(reversed, slightlyHigher) == true);
    CHECK(math::IsDoubleFloatGreater(slightlyHigher, reversed) == true);
    CHECK(math::IsDoubleFloatGreaterOrEqual(slightlyHigher, reversed) == true);
    CHECK(math::IsDoubleFloatEqual(reversed, slightlyHigher) == false);
    CHECK(math::CompareDoubleFloat(reversed, slightlyHigher) == -1);
    CHECK(math::CompareDoubleFloat(slightlyHigher, reversed) == 1);
    CHECK(math::CompareDoubleFloat(reversed, reversed) == 0);
    CHECK(math::IsDoubleFloatEqual(math::MakeDoubleFloat(-0.0F), math::MakeDoubleFloat(0.0F)) == true);

    // NaN comparisons are unordered (false for predicates, 0 for three-way CompareDoubleFloat).
    const math::DoubleFloat nanValue = math::MakeDoubleFloat(std::numeric_limits<float32>::quiet_NaN());
    CHECK(math::IsDoubleFloatEqual(nanValue, nanValue) == false);
    CHECK(math::IsDoubleFloatLess(nanValue, reversed) == false);
    CHECK(math::IsDoubleFloatLessOrEqual(nanValue, reversed) == false);
    CHECK(math::IsDoubleFloatGreater(nanValue, reversed) == false);
    CHECK(math::IsDoubleFloatGreaterOrEqual(nanValue, reversed) == false);
    CHECK(math::CompareDoubleFloat(nanValue, reversed) == 0);
}

TEST_CASE("DoubleFloat arithmetic meets Joldes-Muller-Popescu error bounds against binary64", "[math][double-float]")
{
    const float64 pi = math::kPi;
    const float64 euler = 2.71828182845904523536;
    const float64 rootTwo = 1.41421356237309504880;

    // Verify stored constants match binary64 within half a DoubleFloat ulp.
    CheckRelativeError(math::DOUBLE_FLOAT_PI, math::kPi, 1.0);
    CheckRelativeError(math::DOUBLE_FLOAT_TAU, math::kTau, 1.0);
    CheckRelativeError(math::DOUBLE_FLOAT_HALF_PI, math::kHalfPi, 1.0);

    const math::DoubleFloat values[] = {
        SplitFloat64(pi),
        SplitFloat64(-euler),
        SplitFloat64(rootTwo),
        SplitFloat64(1.0 + 0x1.0p-24 + 0x1.0p-40),
        SplitFloat64(12345.678901234567),
        SplitFloat64(-0.000123456789012345),
        SplitFloat64(1.0 / 3.0),
        SplitFloat64(1.0 / 7.0),
    };
    const float32 scalars[] = {0.5F, -3.0F, 1.25F, 7.125F, 0.1F, -0.001F};

    for (const math::DoubleFloat first : values)
    {
        const float64 firstF64 = ToFloat64(first);
        // Square root (positive operands).
        if (firstF64 > 0.0)
        {
            CheckRelativeError(math::ComputeDoubleFloatSquareRoot(first), math::Sqrt(firstF64), 2.5);
        }
        for (const math::DoubleFloat second : values)
        {
            const float64 secondF64 = ToFloat64(second);
            // AccurateDWPlusDW: <= 3 u^2 + 13 u^3 (~3 ulps).
            CheckRelativeError(math::AddDoubleFloat(first, second), firstF64 + secondF64, 4.0);
            CheckRelativeError(math::SubtractDoubleFloat(first, second), firstF64 - secondF64, 4.0);
            // DWTimesDW3: <= 4 u^2.
            CheckRelativeError(math::MultiplyDoubleFloat(first, second), firstF64 * secondF64, 4.5);
            // DWDivDW2: <= 10 u^2.
            CheckRelativeError(math::DivideDoubleFloat(first, second), firstF64 / secondF64, 10.5);
        }
        for (const float32 scalar : scalars)
        {
            const float64 scalarF64 = static_cast<float64>(scalar);
            // DWPlusFP: <= 2 u^2.
            CheckRelativeError(math::AddDoubleFloat(first, scalar), firstF64 + scalarF64, 2.5);
            CheckRelativeError(math::SubtractDoubleFloat(first, scalar), firstF64 - scalarF64, 2.5);
            // DWTimesFP1: <= 2 u^2.
            CheckRelativeError(math::MultiplyDoubleFloat(first, scalar), firstF64 * scalarF64, 2.5);
            // DWDivFP: <= 3 u^2.
            CheckRelativeError(math::DivideDoubleFloat(first, scalar), firstF64 / scalarF64, 3.5);
        }
    }

    // Exact cancellation: (a + b) - a == b when b is far below float32 ulp(a).
    const float32 large = 1.0F;
    const float32 tiny = 0x1.0p-30F;
    const math::DoubleFloat cancelled = math::SubtractDoubleFloat(math::MakeDoubleFloat(large, tiny), large);
    CHECK(cancelled.High == tiny);
    CHECK(cancelled.Low == 0.0F);

    // Exact subtraction of two float32 values preserves full difference.
    const float32 slightlyLarger = 1024.0F;
    const float32 smallOffset = 0x1.0p-20F;
    const math::DoubleFloat exactDiff = math::SubtractFloat32Exact(slightlyLarger, smallOffset);
    CHECK(ToFloat64(exactDiff) == static_cast<float64>(slightlyLarger) - static_cast<float64>(smallOffset));
}

TEST_CASE("DoubleFloat documents non-finite, overflow and subnormal edge behavior", "[math][double-float]")
{
    const float32 fltMax = std::numeric_limits<float32>::max();
    const float32 fltMin = std::numeric_limits<float32>::min();

    // Overflow propagates NaN from the error term back into High through QuickTwoSum, yielding {NaN, NaN}.
    const math::DoubleFloat overflowSum = math::AddDoubleFloat(math::MakeDoubleFloat(fltMax), fltMax);
    CHECK(math::IsNaN(overflowSum.High) == true);
    CHECK(math::IsNaN(overflowSum.Low) == true);

    const math::DoubleFloat overflowProduct = math::MultiplyDoubleFloat(math::MakeDoubleFloat(fltMax), 2.0F);
    CHECK(math::IsNaN(overflowProduct.High) == true);
    CHECK(math::IsNaN(overflowProduct.Low) == true);

    // Square root of zero and negative inputs.
    const math::DoubleFloat zeroRoot = math::ComputeDoubleFloatSquareRoot(math::MakeDoubleFloat(0.0F));
    CHECK(zeroRoot.High == 0.0F);
    CHECK(zeroRoot.Low == 0.0F);
    const math::DoubleFloat negativeRoot = math::ComputeDoubleFloatSquareRoot(math::MakeDoubleFloat(-1.0F));
    CHECK(math::IsNaN(negativeRoot.High) == true);
    const math::DoubleFloat negativeLowRoot = math::ComputeDoubleFloatSquareRoot(math::MakeDoubleFloat(0.0F, -1e-10F));
    CHECK(math::IsNaN(negativeLowRoot.High) == true);

    // Sqrt at FLT_MAX stays finite and accurate.
    CheckRelativeError(math::ComputeDoubleFloatSquareRoot(math::MakeDoubleFloat(fltMax)),
                       math::Sqrt(static_cast<float64>(fltMax)),
                       2.5);

    // Subnormal inputs: TwoSum remains exact in IEEE without FTZ; TwoProduct loses Low precision below FLT_MIN.
    const float32 subnormal = fltMin * 0.25F;
    const math::DoubleFloat subSum = math::AddDoubleFloat(math::MakeDoubleFloat(fltMin), subnormal);
    CHECK(ToFloat64(subSum) == static_cast<float64>(fltMin) + static_cast<float64>(subnormal));
    const math::DoubleFloat tinyProduct = math::MultiplyDoubleFloat(math::MakeDoubleFloat(fltMin), 0.5F);
    CHECK(tinyProduct.High == fltMin * 0.5F);
}

TEST_CASE("DoubleFloat long-distance propagation phase matches binary64 over thousands of wavelengths",
          "[math][double-float]")
{
    const float32 wavelengthF32 = 0.005F; // 5 mm design wavelength.
    const math::DoubleFloat wavelength = math::MakeDoubleFloat(wavelengthF32);
    const float64 wavelengthF64 = static_cast<float64>(wavelengthF32);

    // Distances spanning 10^4 to 10^6 wavelengths from float32-stored positions.
    const float32 sourceX = 1.25F;
    const float32 sourceY = -2.5F;
    const float32 sourceZ = 0.75F;
    const float32 distances[] = {50.0F, 500.0F, 5000.0F}; // 10k, 100k, 1M wavelengths.
    for (const float32 offsetX : distances)
    {
        const float32 receiverX = sourceX + offsetX;
        const float32 receiverY = sourceY + 3.125F;
        const float32 receiverZ = sourceZ - 1.375F;

        const float64 dx = static_cast<float64>(receiverX) - static_cast<float64>(sourceX);
        const float64 dy = static_cast<float64>(receiverY) - static_cast<float64>(sourceY);
        const float64 dz = static_cast<float64>(receiverZ) - static_cast<float64>(sourceZ);
        const float64 distanceF64 = math::Sqrt(dx * dx + dy * dy + dz * dz);
        const float64 cyclesF64 = distanceF64 / wavelengthF64;
        const float64 fracF64 = cyclesF64 - math::Floor(cyclesF64);

        const math::DoubleFloat distance =
            math::ComputeDoubleFloatDistance(sourceX, sourceY, sourceZ, receiverX, receiverY, receiverZ);
        CheckRelativeError(distance, distanceF64, 16.0);

        const math::DoubleFloat frac = math::ComputeDoubleFloatFractionalCycles(distance, wavelength);
        const float64 cycleError = math::Abs(ToFloat64(frac) - fracF64);
        const float64 wrappedError = math::Min(cycleError, 1.0 - cycleError);
        // At 10^6 wavelengths, error stays below 1e-7 cycles (vs > 1e-2 cycles in float32).
        CHECK(wrappedError < 1e-7);

        const math::Complex32 actualPhase = math::EvaluateDoubleFloatPhase(math::NegateDoubleFloat(frac));
        const float64 expectedReal = math::Cos(-math::kTau * fracF64);
        const float64 expectedImag = math::Sin(-math::kTau * fracF64);
        CHECK(math::Abs(static_cast<float64>(actualPhase.Real) - expectedReal) < 1e-6);
        CHECK(math::Abs(static_cast<float64>(actualPhase.Imaginary) - expectedImag) < 1e-6);
    }

    // Cardinal phases and tiny perturbations around 0.25 cycles avoid cancellation near pi/2.
    const float64 cardinalCycles[] = {0.0, 0.25, 0.5, 0.75, 1.0, 0.25 + 1e-7, 0.25 - 1e-7, -0.25 + 1e-7};
    for (const float64 cycle : cardinalCycles)
    {
        const math::Complex32 actual = math::EvaluateDoubleFloatPhase(SplitFloat64(cycle));
        const float64 expectedReal = math::Cos(math::kTau * cycle);
        const float64 expectedImag = math::Sin(math::kTau * cycle);
        CHECK(math::Abs(static_cast<float64>(actual.Real) - expectedReal) < 5e-7);
        CHECK(math::Abs(static_cast<float64>(actual.Imaginary) - expectedImag) < 5e-7);
    }
}
