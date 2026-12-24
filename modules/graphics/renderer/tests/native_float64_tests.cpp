#include "compute_buffer_probe.h"
#include "native_float64.h"
#include "native_float64_layout.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/complex.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
using namespace ludus::foundation::math;
using Probe = StaticArray<Complex64, LUDUS_FP64_SLOT_COUNT>;
static_assert(sizeof(Probe) == LUDUS_FP64_SLOT_COUNT * 2 * sizeof(float64));

constexpr float64 LOW_BIT = 0x1p-45;
constexpr usize EDGE_COUNT = 16;
constexpr StaticArray<Complex64, EDGE_COUNT> EDGE_VALUES{{
    {},
    {-4, 0},
    {-4, -0.0},
    {-4, LOW_BIT},
    {-4, -LOW_BIT},
    {0, 1},
    {0, -1},
    {1 + LOW_BIT, 1 - LOW_BIT},
    {1, kPi},
    {1, -kPi},
    {-1, 2 * kPi},
    {-1, -2 * kPi},
    {709.5, 0.25},
    {-708, -0.25},   // The imaginary component is subnormal and can flush on the GPU.
    {-708, kPi / 4}, // Both components must survive close to the normal threshold.
    {1e-120, -1e-120},
}};
constexpr usize SWEEP_STEPS = 512;
constexpr uint32 PROBE_COUNT = EDGE_COUNT + SWEEP_STEPS + 1;
constexpr float64 ARITHMETIC_TOLERANCE = 2e-14;
constexpr float64 EXPONENTIAL_TOLERANCE = 1e-13;

void CheckComponents(Complex64 actual, Complex64 expected, float64 scale = 1, float64 tolerance = ARITHMETIC_TOLERANCE)
{
    REQUIRE(IsFinite(actual.Real) == true);
    REQUIRE(IsFinite(actual.Imaginary) == true);
    CHECK(Abs(actual.Real - expected.Real) <= tolerance * Max(scale, Abs(expected.Real)));
    CHECK(Abs(actual.Imaginary - expected.Imaginary) <= tolerance * Max(scale, Abs(expected.Imaginary)));
}
} // namespace

TEST_CASE("Native float64 preserves Complex64 arithmetic, principal branches and reduced phases",
          "[renderer][gpu][reference-compute][shader-float64]")
{
    StaticArray<Probe, PROBE_COUNT> probes{};
    for (usize i = 0; i < PROBE_COUNT; ++i)
    {
        const float64 t = i < EDGE_COUNT ? 0 : static_cast<float64>(i - EDGE_COUNT) / SWEEP_STEPS;
        probes[i][LUDUS_FP64_VALUE] = i < EDGE_COUNT ? EDGE_VALUES[i] : Complex64{16 * t - 8, (4 * t - 2) * kPi};
        probes[i][LUDUS_FP64_OTHER] = {1 + t + LOW_BIT, 2 * t - 0.75};
    }
    const StaticArray<Probe, PROBE_COUNT> inputs = probes;
    ludus::renderer_tests::RunComputeBufferProbe(ludus::shaders::native_float64::Compute(),
                                                 PROBE_COUNT,
                                                 {reinterpret_cast<uint8*>(probes.GetData()), sizeof(probes)},
                                                 true);

    for (usize i = 0; i < PROBE_COUNT; ++i)
    {
        CAPTURE(i);
        const Probe& probe = probes[i];
        const Complex64 value = inputs[i][LUDUS_FP64_VALUE];
        const Complex64 other = inputs[i][LUDUS_FP64_OTHER];
        CheckComponents(probe[LUDUS_FP64_SUM], AddComplex(value, other));
        CheckComponents(probe[LUDUS_FP64_DIFFERENCE], SubtractComplex(value, other));
        CheckComponents(probe[LUDUS_FP64_PRODUCT], MultiplyComplex(value, other));
        CheckComponents(probe[LUDUS_FP64_QUOTIENT], DivideComplex(value, other));
        CheckComponents(probe[LUDUS_FP64_CONJUGATE], ConjugateComplex(value));
        CheckComponents(probe[LUDUS_FP64_SCALED], ScaleComplex(value, other.Real));
        CheckComponents(probe[LUDUS_FP64_MODULI],
                        {ComputeComplexMagnitude(value), ComputeComplexSquaredMagnitude(value)},
                        0);
        CheckComponents(probe[LUDUS_FP64_ROOT], ComputeComplexSquareRoot(value), 0);
        CheckComponents(probe[LUDUS_FP64_PHASE], {ComputeComplexPhase(value), ComputeComplexPhase(other)});
        Complex64 exponential = ComputeComplexExponential(value);
        constexpr float64 MIN_NORMAL = 0x1p-1022;
        if (Abs(exponential.Imaginary) < MIN_NORMAL && probe[LUDUS_FP64_EXPONENTIAL].Imaginary == 0)
        {
            // The RHI does not request the optional denormal preservation mode.
            exponential.Imaginary = 0;
        }
        CheckComponents(probe[LUDUS_FP64_EXPONENTIAL], exponential, Exp(value.Real), EXPONENTIAL_TOLERANCE);
        CheckComponents(probe[LUDUS_FP64_POLAR], MakeComplexPolar(Abs(other.Real), value.Imaginary));
        // A binary32 intermediate would lose this difference even if storage were binary64.
        if (value.Real == 1 + LOW_BIT)
        {
            CHECK(probe[LUDUS_FP64_DIFFERENCE].Real == 0);
            CHECK(probe[LUDUS_FP64_SUM].Real == 2 + 2 * LOW_BIT);
        }
    }
}
