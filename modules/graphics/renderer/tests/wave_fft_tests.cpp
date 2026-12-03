#include "wave_fft/optical_fft_capture_fixture.h"
#include "wave_fft_reference.h"

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::graphics::renderer::test;
namespace internal = ludus::graphics::renderer::internal;
namespace math = ludus::foundation::math;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
} // namespace

TEST_CASE("CPU optical FFT matches the independent binary64 DFT", "[renderer][wave-fft]")
{
    for (usize index = 0; index < FFT_FIXTURE_COUNT; ++index)
    {
        const WaveFftFixture fixture = static_cast<WaveFftFixture>(index);
        const ComplexGrid input = MakeFftInput(fixture);
        const FftGrids measured = ComputeCpuFftGrids(input);
        CheckFftGrids(fixture, input, measured, CPU_FFT_TOLERANCE);
    }
}

TEST_CASE("CPU optical connection matches direct DFT through an asymmetric aperture", "[renderer][wave-fft]")
{
    internal::ReferenceSceneData scene;
    MakeAsymmetricAperture(scene);
    renderer::WaveField measured;
    REQUIRE(
        internal::EvaluateWaveConnection(scene, {}, {0, 0, 1}, APERTURE_DISTANCE_WORLD, WAVELENGTH_WORLD, measured) ==
        rhi::RasterStatus::Ready);
    const ComplexField expected = ComputeDirectApertureField();
    const math::Vector3d captureGolden = ludus::test::wave_fft::APERTURE_FIELD_POWER;
    CHECK(std::abs(expected.real() - captureGolden.X) <= CPU_FFT_TOLERANCE.Absolute);
    CHECK(std::abs(expected.imag() - captureGolden.Y) <= CPU_FFT_TOLERANCE.Absolute);
    CHECK(std::abs(std::norm(expected) - captureGolden.Z) <= CPU_FFT_TOLERANCE.Absolute);
    const float64 realError = measured.Real - expected.real();
    const float64 imaginaryError = measured.Imaginary - expected.imag();
    const float64 powerError = std::norm(ComplexField{measured.Real, measured.Imaginary}) - std::norm(expected);
    CAPTURE(realError, imaginaryError, powerError);
    CHECK(std::abs(realError) <= CPU_FFT_TOLERANCE.Absolute);
    CHECK(std::abs(imaginaryError) <= CPU_FFT_TOLERANCE.Absolute);
    CHECK(std::abs(powerError) <= CPU_FFT_TOLERANCE.Absolute);
}
