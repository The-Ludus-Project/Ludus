#pragma once

#include "../src/internal/wave_connection.h"
#include "wave_fft/main_shaders/wave_fft_capture_layout.h"

#include <complex>

namespace ludus::graphics::renderer::test
{
using namespace ludus::foundation;
using ComplexField = std::complex<float64>;
inline constexpr usize GRID_AXIS = LUDUS_WAVE_CONNECTION_AXIS;
inline constexpr usize GRID_CELLS = internal::WAVE_GRID_CELLS;
using ComplexGrid = StaticArray<ComplexField, GRID_CELLS>;

inline constexpr float64 HALF_WIDTH_WORLD = 0.5;
inline constexpr float64 WAVELENGTH_WORLD = LUDUS_FFT_CAPTURE_WAVELENGTH_WORLD;
inline constexpr float64 FIRST_DISTANCE_WORLD = 0.375;
inline constexpr float64 SECOND_DISTANCE_WORLD = 0.625;
inline constexpr usize RECEIVER_CELL = (GRID_AXIS / 2) * GRID_AXIS + GRID_AXIS / 2;

enum class WaveFftFixture : uint8
{
    Impulse,
    Constant,
    ModeX,
    ModeY,
    Asymmetric,
    TwoModes,
    NearNull,
    Constructive,
    Count,
};

enum class WaveFftOperation : uint8
{
    Forward,
    Identity,
    Propagate,
    Compose,
    Count,
};

inline constexpr usize FFT_FIXTURE_COUNT = static_cast<usize>(WaveFftFixture::Count);
inline constexpr usize FFT_OPERATION_COUNT = static_cast<usize>(WaveFftOperation::Count);
using FftGrids = StaticArray<ComplexGrid, FFT_OPERATION_COUNT>;

/// Component budgets include an absolute tolerance at unit input scale and a relative tolerance above the phase floor.
struct FftTolerance final
{
    float64 Absolute;
    float64 Relative;
};
inline constexpr FftTolerance CPU_FFT_TOLERANCE{2e-13, 2e-13};
inline constexpr FftTolerance GPU_FFT_TOLERANCE{4e-6, 8e-6};

[[nodiscard]] const char* GetFftFixtureName(WaveFftFixture fixture);
[[nodiscard]] ComplexGrid MakeFftInput(WaveFftFixture fixture);
[[nodiscard]] ComplexGrid ComputeDirectTransform(const ComplexGrid& input, bool isInverse);
struct DirectPropagation final
{
    float64 DistanceWorld;
    float64 WavelengthWorld = WAVELENGTH_WORLD;
    float64 HalfWidthWorld = HALF_WIDTH_WORLD;
};
[[nodiscard]] ComplexGrid PropagateDirect(const ComplexGrid& input, const DirectPropagation& propagation);
[[nodiscard]] float64 ComputeGridPower(const ComplexGrid& field);
[[nodiscard]] float64 ComputeInputScale(const ComplexGrid& input);
[[nodiscard]] float64 ComputePhaseFloor(const ComplexGrid& input);
[[nodiscard]] bool IsWithinFftTolerance(ComplexField actual,
                                        ComplexField expected,
                                        float64 absoluteBudget,
                                        float64 relativeTolerance,
                                        float64 phaseFloor);
[[nodiscard]] FftGrids ComputeCpuFftGrids(const ComplexGrid& input);
void CheckFftGrids(WaveFftFixture fixture, const ComplexGrid& input, const FftGrids& actual, FftTolerance tolerance);
void WriteFftReplayGrid(const char* backend,
                        WaveFftFixture fixture,
                        const ComplexGrid& expected,
                        const ComplexGrid& actual,
                        float64 phaseFloor);

inline constexpr float64 APERTURE_DISTANCE_WORLD = LUDUS_FFT_CAPTURE_DISTANCE_WORLD;
inline constexpr float32 APERTURE_DEPTH_WORLD = static_cast<float32>(LUDUS_FFT_CAPTURE_DEPTH_WORLD);
inline constexpr float32 APERTURE_LEFT_WORLD = static_cast<float32>(LUDUS_FFT_CAPTURE_LEFT_WORLD);
inline constexpr float32 APERTURE_BOTTOM_WORLD = static_cast<float32>(LUDUS_FFT_CAPTURE_BOTTOM_WORLD);
inline constexpr float32 APERTURE_OUTER_EDGE_WORLD = static_cast<float32>(LUDUS_FFT_CAPTURE_OUTER_EDGE_WORLD);
inline constexpr float64 GPU_APERTURE_COMPONENT_BUDGET = 4e-5;
inline constexpr float64 GPU_APERTURE_POWER_BUDGET = 8e-5;

void MakeAsymmetricAperture(internal::ReferenceSceneData& outScene);
[[nodiscard]] ComplexField ComputeDirectApertureField();
} // namespace ludus::graphics::renderer::test
