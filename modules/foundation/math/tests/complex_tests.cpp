#include <ludus/foundation/math/complex.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/status.hpp>

#include <limits>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
template <class Scalar>
void CheckComplex()
{
    using Value = math::ComplexValue<Scalar>;
    constexpr Scalar TOLERANCE = 16 * std::numeric_limits<Scalar>::epsilon();
    const auto check = [](Value actual, Value expected) {
        CHECK(math::Abs(actual.Real - expected.Real) <= TOLERANCE);
        CHECK(math::Abs(actual.Imaginary - expected.Imaginary) <= TOLERANCE);
    };
    const Value first{3, 4};
    const Value second{1, -2};
    check(math::AddComplex(first, second), {4, 2});
    check(math::SubtractComplex(first, second), {2, 6});
    check(math::MultiplyComplex(first, second), {11, -2});
    check(math::ConjugateComplex(first), {3, -4});
    check(math::ScaleComplex(second, Scalar{2}), {2, -4});
    CHECK(math::ComputeComplexSquaredMagnitude(first) == 25);
    CHECK(math::ComputeComplexMagnitude(first) == 5);
    const Scalar pi = static_cast<Scalar>(math::kPi);
    CHECK(math::ComputeComplexPhase(Value{}) == 0);
    CHECK(math::ComputeComplexPhase(Value{-1, -Scalar{0}}) == pi);
    check(math::MakeComplexPolar(Scalar{2}, pi / 2), {0, 2});
    check(math::ComputeComplexExponential(Value{0, pi}), {-1, 0});
    check(math::ComputeComplexSquareRoot(Value{}), {});
    check(math::ComputeComplexSquareRoot(Value{-4, -Scalar{0}}), {0, 2});
    check(math::ComputeComplexSquareRoot(Value{-3, -4}), {1, -2});
    check(math::ComputeComplexSquareRoot(first), {2, 1});
    const Scalar large = std::numeric_limits<Scalar>::max();
    const Scalar small = std::numeric_limits<Scalar>::min();
    CHECK(math::ComputeComplexMagnitude(Value{small, 0}) == small);
    CHECK(math::IsFinite(math::ComputeComplexSquareRoot(Value{large, large}).Real) == true);
    Value result{};
    REQUIRE(math::TryDivideComplex(first, second, result) == math::MathStatus::Success);
    check(result, {-1, 2});
    check(math::DivideComplex(Value{large, large}, Value{large, -large}), {0, 1});
    check(math::DivideComplex(Value{small, small}, Value{small, small}), {1, 0});
    const Value sentinel = result;
    CHECK(math::TryDivideComplex(first, Value{}, result) == math::MathStatus::Degenerate);
    check(result, sentinel);
    CHECK(math::TryDivideComplex(Value{large, 0}, Value{small, 0}, result) == math::MathStatus::OutOfRange);
    check(result, sentinel);
    CHECK(math::TryDivideComplex(Value{std::numeric_limits<Scalar>::infinity(), 0}, first, result) ==
          math::MathStatus::NonFiniteInput);
    check(result, sentinel);
    CHECK(math::TryDivideComplex(first, Value{0, std::numeric_limits<Scalar>::quiet_NaN()}, result) ==
          math::MathStatus::NonFiniteInput);
    check(result, sentinel);
}
} // namespace
TEST_CASE("Complex arithmetic respects scales, principal branches and checked outputs", "[math][complex]")
{
    CheckComplex<float32>();
    CheckComplex<float64>();
}
