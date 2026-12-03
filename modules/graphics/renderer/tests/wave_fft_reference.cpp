#include "wave_fft_reference.h"

#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <numbers>

namespace ludus::graphics::renderer::test
{
namespace
{
constexpr float64 PI = std::numbers::pi_v<float64>;
constexpr float64 FIRST_MODE_X = 7;
constexpr float64 FIRST_MODE_Y = -2;
constexpr float64 SECOND_MODE_X = -3;
constexpr float64 SECOND_MODE_Y = 5;
constexpr float64 NULL_RESIDUAL = 1.0 / 1048576;
constexpr usize FIRST_IMPULSE_CELL = 1 * GRID_AXIS + 3;
constexpr usize SECOND_IMPULSE_CELL = 6 * GRID_AXIS + 9;

/// Thanks to Kenneth Moreland and Edward Angel, "The FFT on a GPU", GH '03, §§2–4,
/// https://www.kennethmoreland.com/fftgpu/fftgpu.pdf, for the transform/filter/inverse framing.
/// Sum the 2D definition directly, with complex input throughout and no FFT ordering or twiddle recurrence.
[[nodiscard]] float64 ComputeFrequency(usize index, float64 periodWorld)
{
    const isize bin = static_cast<isize>(index);
    const isize axis = static_cast<isize>(GRID_AXIS);
    // Unshifted bins [0, ..., N/2, -N/2+1, ..., -1] on both axes.
    return static_cast<float64>(bin <= axis / 2 ? bin : bin - axis) / periodWorld;
}

[[nodiscard]] ComplexField NarrowComponents(ComplexField value)
{
    return {static_cast<float64>(static_cast<float32>(value.real())),
            static_cast<float64>(static_cast<float32>(value.imag()))};
}

[[nodiscard]] ComplexField MakeMode(usize x, usize y, float64 frequencyX, float64 frequencyY)
{
    return std::polar(1.0,
                      2 * PI * (frequencyX * static_cast<float64>(x) + frequencyY * static_cast<float64>(y)) /
                          static_cast<float64>(GRID_AXIS));
}

[[nodiscard]] ComplexField MakeSecondModeWeight()
{
    // At the origin, the two propagated modes cancel. This leaves visible unresolved cells in the replay.
    const float64 squaredBinDifference = FIRST_MODE_X * FIRST_MODE_X + FIRST_MODE_Y * FIRST_MODE_Y -
                                         SECOND_MODE_X * SECOND_MODE_X - SECOND_MODE_Y * SECOND_MODE_Y;
    const float64 periodWorld = 2 * HALF_WIDTH_WORLD;
    const float64 relativeAngle = -PI * WAVELENGTH_WORLD * (FIRST_DISTANCE_WORLD + SECOND_DISTANCE_WORLD) *
                                  squaredBinDifference / (periodWorld * periodWorld);
    return -std::polar(1.0, relativeAngle);
}

[[nodiscard]] ComplexGrid MakeCoherentImpulses(bool shouldCancel)
{
    ComplexGrid first{};
    ComplexGrid second{};
    first[FIRST_IMPULSE_CELL] = {1, 0.5};
    second[SECOND_IMPULSE_CELL] = {1, 0};
    const ComplexField firstContribution = PropagateDirect(first,
                                                           FIRST_DISTANCE_WORLD + SECOND_DISTANCE_WORLD,
                                                           WAVELENGTH_WORLD,
                                                           HALF_WIDTH_WORLD)[RECEIVER_CELL];
    const ComplexField secondContribution = PropagateDirect(second,
                                                            FIRST_DISTANCE_WORLD + SECOND_DISTANCE_WORLD,
                                                            WAVELENGTH_WORLD,
                                                            HALF_WIDTH_WORLD)[RECEIVER_CELL];
    // Thanks to Eva Darulova and Viktor Kuncak, "Trustworthy Numerical Computation in Scala", OOPSLA '11, §§1–2,
    // https://lara.epfl.ch/~kuncak/papers/DarulovaKuncak11TrustworthyNumericalComputationinScala.pdf, for separating
    // roundoff from the mathematical result. Round the weights once so all three paths receive identical inputs.
    const float64 scale = shouldCancel == true ? -1 + NULL_RESIDUAL : 1;
    first[SECOND_IMPULSE_CELL] = NarrowComponents(scale * firstContribution / secondContribution);
    return first;
}

[[nodiscard]] internal::WaveGrid MakeCpuGrid(const ComplexGrid& grid)
{
    internal::WaveGrid result;
    for (usize cell = 0; cell < GRID_CELLS; ++cell)
    {
        result[cell] = {grid[cell].real(), grid[cell].imag()};
    }
    return result;
}

[[nodiscard]] ComplexGrid ReadCpuGrid(const internal::WaveGrid& grid)
{
    ComplexGrid result;
    for (usize cell = 0; cell < GRID_CELLS; ++cell)
    {
        result[cell] = {grid[cell].Real, grid[cell].Imaginary};
    }
    return result;
}

void PropagateCpu(internal::WaveGrid& inoutGrid, float64 distanceWorld)
{
    internal::PropagateGrid(inoutGrid, {distanceWorld, WAVELENGTH_WORLD, HALF_WIDTH_WORLD});
}
} // namespace

const char* GetFftFixtureName(WaveFftFixture fixture)
{
    switch (fixture)
    {
        case WaveFftFixture::Impulse:
            return "impulse";
        case WaveFftFixture::Constant:
            return "constant";
        case WaveFftFixture::ModeX:
            return "mode-x";
        case WaveFftFixture::ModeY:
            return "mode-y";
        case WaveFftFixture::Asymmetric:
            return "asymmetric";
        case WaveFftFixture::TwoModes:
            return "two-modes";
        case WaveFftFixture::NearNull:
            return "near-null";
        case WaveFftFixture::Constructive:
            return "constructive";
        case WaveFftFixture::Count:
            break;
    }
    return "invalid fixture";
}

ComplexGrid MakeFftInput(WaveFftFixture fixture)
{
    if (fixture == WaveFftFixture::NearNull || fixture == WaveFftFixture::Constructive)
    {
        return MakeCoherentImpulses(fixture == WaveFftFixture::NearNull);
    }
    ComplexGrid field{};
    for (usize y = 0; y < GRID_AXIS; ++y)
    {
        for (usize x = 0; x < GRID_AXIS; ++x)
        {
            ComplexField& sample = field[y * GRID_AXIS + x];
            switch (fixture)
            {
                case WaveFftFixture::Impulse:
                    if (y * GRID_AXIS + x == FIRST_IMPULSE_CELL)
                    {
                        sample = {1, 0.5};
                    }
                    break;
                case WaveFftFixture::Constant:
                    sample = {0.5, -0.25};
                    break;
                case WaveFftFixture::ModeX:
                    sample = MakeMode(x, y, FIRST_MODE_X, 0);
                    break;
                case WaveFftFixture::ModeY:
                    sample = MakeMode(x, y, 0, FIRST_MODE_Y);
                    break;
                case WaveFftFixture::Asymmetric:
                    sample = {static_cast<float64>((x * 11 + y * 7 + x * y) % 19) / 16 - 0.5,
                              static_cast<float64>((x * 5 + y * 3 + y * y) % 13) / 8 - 0.5};
                    break;
                case WaveFftFixture::TwoModes:
                    sample = (MakeMode(x, y, FIRST_MODE_X, FIRST_MODE_Y) +
                              MakeSecondModeWeight() * MakeMode(x, y, SECOND_MODE_X, SECOND_MODE_Y)) *
                             0.5;
                    break;
                case WaveFftFixture::NearNull:
                case WaveFftFixture::Constructive:
                case WaveFftFixture::Count:
                    break;
            }
            sample = NarrowComponents(sample);
        }
    }
    return field;
}

ComplexGrid ComputeDirectTransform(const ComplexGrid& input, bool isInverse)
{
    const float64 signedStep = (isInverse == true ? 2 : -2) * PI / static_cast<float64>(GRID_AXIS);
    const float64 normalization = isInverse == true ? 1.0 / static_cast<float64>(GRID_CELLS) : 1.0;
    ComplexGrid output{};
    for (usize row = 0; row < GRID_AXIS; ++row)
    {
        for (usize column = 0; column < GRID_AXIS; ++column)
        {
            ComplexField sum{};
            for (usize y = 0; y < GRID_AXIS; ++y)
            {
                for (usize x = 0; x < GRID_AXIS; ++x)
                {
                    const float64 angle = signedStep * static_cast<float64>(column * x + row * y);
                    sum += input[y * GRID_AXIS + x] * std::polar(1.0, angle);
                }
            }
            output[row * GRID_AXIS + column] = sum * normalization;
        }
    }
    return output;
}

ComplexGrid
PropagateDirect(const ComplexGrid& input, float64 distanceWorld, float64 wavelengthWorld, float64 halfWidthWorld)
{
    ComplexGrid frequencyField = ComputeDirectTransform(input, false);
    const float64 periodWorld = 2 * halfWidthWorld;
    for (usize y = 0; y < GRID_AXIS; ++y)
    {
        const float64 frequencyY = ComputeFrequency(y, periodWorld);
        for (usize x = 0; x < GRID_AXIS; ++x)
        {
            const float64 frequencyX = ComputeFrequency(x, periodWorld);
            const float64 angle =
                -PI * wavelengthWorld * distanceWorld * (frequencyX * frequencyX + frequencyY * frequencyY);
            frequencyField[y * GRID_AXIS + x] *= std::polar(1.0, angle);
        }
    }
    return ComputeDirectTransform(frequencyField, true);
}

float64 ComputeGridPower(const ComplexGrid& field)
{
    float64 power = 0;
    for (const ComplexField& sample : field)
    {
        power += std::norm(sample);
    }
    return power;
}

float64 ComputeInputScale(const ComplexGrid& input)
{
    float64 scale = 0;
    for (const ComplexField& sample : input)
    {
        scale = math::Max(scale, std::abs(sample));
    }
    return scale;
}

float64 ComputePhaseFloor(const ComplexGrid& input)
{
    constexpr float64 PHASE_FLOOR_RELATIVE_TO_INPUT = 1e-3;
    return PHASE_FLOOR_RELATIVE_TO_INPUT * ComputeInputScale(input);
}

bool IsWithinFftTolerance(ComplexField actual,
                          ComplexField expected,
                          float64 absoluteBudget,
                          float64 relativeTolerance,
                          float64 phaseFloor)
{
    const float64 magnitude = std::abs(expected);
    const float64 budget = absoluteBudget + (magnitude >= phaseFloor ? relativeTolerance * magnitude : 0);
    const ComplexField error = actual - expected;
    return std::abs(error.real()) <= budget && std::abs(error.imag()) <= budget;
}

FftGrids ComputeCpuFftGrids(const ComplexGrid& input)
{
    internal::WaveGrid grid = MakeCpuGrid(input);
    FftGrids results;
    internal::TransformWaveGrid(grid, false);
    results[static_cast<usize>(WaveFftOperation::Forward)] = ReadCpuGrid(grid);
    grid = MakeCpuGrid(input);
    PropagateCpu(grid, 0);
    results[static_cast<usize>(WaveFftOperation::Identity)] = ReadCpuGrid(grid);
    grid = MakeCpuGrid(input);
    PropagateCpu(grid, FIRST_DISTANCE_WORLD + SECOND_DISTANCE_WORLD);
    results[static_cast<usize>(WaveFftOperation::Propagate)] = ReadCpuGrid(grid);
    grid = MakeCpuGrid(input);
    PropagateCpu(grid, FIRST_DISTANCE_WORLD);
    PropagateCpu(grid, SECOND_DISTANCE_WORLD);
    results[static_cast<usize>(WaveFftOperation::Compose)] = ReadCpuGrid(grid);
    return results;
}

void CheckFftGrids(WaveFftFixture fixture, const ComplexGrid& input, const FftGrids& actual, FftTolerance tolerance)
{
    const ComplexGrid direct =
        PropagateDirect(input, FIRST_DISTANCE_WORLD + SECOND_DISTANCE_WORLD, WAVELENGTH_WORLD, HALF_WIDTH_WORLD);
    const FftGrids expected{{ComputeDirectTransform(input, false), input, direct, direct}};
    const float64 phaseFloor = ComputePhaseFloor(input);
    const float64 inputScale = ComputeInputScale(input);
    const float64 inputPower = ComputeGridPower(input);
    CAPTURE(GetFftFixtureName(fixture), phaseFloor, inputPower);
    for (usize operation = 0; operation < FFT_OPERATION_COUNT; ++operation)
    {
        const bool isForward = operation == static_cast<usize>(WaveFftOperation::Forward);
        const float64 transformScale = isForward == true ? static_cast<float64>(GRID_CELLS) : 1.0;
        const float64 absoluteBudget = tolerance.Absolute * inputScale * transformScale;
        for (usize cell = 0; cell < GRID_CELLS; ++cell)
        {
            const ComplexField value = expected[operation][cell];
            const ComplexField measured = actual[operation][cell];
            const ComplexField error = measured - value;
            const float64 realError = error.real();
            const float64 imaginaryError = error.imag();
            const float64 magnitude = std::abs(value);
            CAPTURE(operation, cell, realError, imaginaryError, magnitude, absoluteBudget);
            CHECK(IsWithinFftTolerance(measured,
                                       value,
                                       absoluteBudget,
                                       tolerance.Relative,
                                       phaseFloor * transformScale) == true);
            if (magnitude >= phaseFloor * transformScale)
            {
                const float64 phaseError = std::arg(measured * std::conj(value));
                const float64 phaseBudget = 2 * (absoluteBudget / magnitude + tolerance.Relative);
                CAPTURE(phaseError, phaseBudget);
                CHECK(std::abs(phaseError) <= phaseBudget);
            }
        }
        // Parseval for the unnormalized forward transform, and unit-modulus propagation for the other cases.
        const float64 measuredPower = ComputeGridPower(actual[operation]) / transformScale;
        const float64 powerBudget = 4 * (tolerance.Absolute + tolerance.Relative) * inputPower;
        CAPTURE(operation, measuredPower, powerBudget);
        CHECK(std::abs(measuredPower - inputPower) <= powerBudget);
    }
    if (fixture == WaveFftFixture::NearNull || fixture == WaveFftFixture::Constructive)
    {
        const ComplexField expectedReceiver = direct[RECEIVER_CELL];
        const ComplexField measuredReceiver = actual[static_cast<usize>(WaveFftOperation::Propagate)][RECEIVER_CELL];
        const ComplexField receiverError = measuredReceiver - expectedReceiver;
        const float64 absoluteBudget = tolerance.Absolute * inputScale;
        UNSCOPED_INFO(GetFftFixtureName(fixture)
                      << " receiver errors Re=" << receiverError.real() << " Im=" << receiverError.imag()
                      << " power error=" << std::norm(measuredReceiver) - std::norm(expectedReceiver) << " phase "
                      << (std::abs(expectedReceiver) >= phaseFloor ? "resolved" : "unresolved"));
        const float64 magnitude = std::abs(expectedReceiver);
        const float64 componentBudget = absoluteBudget + (magnitude >= phaseFloor ? tolerance.Relative * magnitude : 0);
        const float64 fieldBudget = std::sqrt(2.0) * componentBudget;
        const float64 powerBudget = 2 * magnitude * fieldBudget + fieldBudget * fieldBudget;
        CHECK(std::abs(std::norm(measuredReceiver) - std::norm(expectedReceiver)) <= powerBudget);
        if (fixture == WaveFftFixture::NearNull)
        {
            CHECK(std::abs(expectedReceiver) < phaseFloor);
            constexpr float64 MATERIAL_RESIDUAL_AT_UNIT_SCALE = 5e-5;
            CHECK(IsWithinFftTolerance(expectedReceiver + MATERIAL_RESIDUAL_AT_UNIT_SCALE * inputScale,
                                       expectedReceiver,
                                       absoluteBudget,
                                       tolerance.Relative,
                                       phaseFloor) == false);
        }
        else
        {
            CHECK(std::abs(expectedReceiver) > phaseFloor);
        }
    }
}

void WriteFftReplayGrid(const char* backend,
                        WaveFftFixture fixture,
                        const ComplexGrid& expected,
                        const ComplexGrid& actual,
                        float64 phaseFloor)
{
    const char* pathOrNull = std::getenv("LUDUS_WAVE_FFT_REPLAY");
    if (pathOrNull == nullptr)
    {
        return;
    }
    std::ofstream output(pathOrNull, std::ios::app);
    REQUIRE(output.is_open() == true);
    output << std::setprecision(17);
    for (usize cell = 0; cell < GRID_CELLS; ++cell)
    {
        output << GetFftFixtureName(fixture) << ',' << backend << ',' << cell % GRID_AXIS << ',' << cell / GRID_AXIS
               << ',' << expected[cell].real() << ',' << expected[cell].imag() << ',' << actual[cell].real() << ','
               << actual[cell].imag() << ',' << phaseFloor << '\n';
    }
    output.flush();
    REQUIRE(output.good() == true);
}

void MakeAsymmetricAperture(internal::ReferenceSceneData& outScene)
{
    using math::Vector3;
    const Vector3 lowerLeft{APERTURE_LEFT_WORLD, APERTURE_BOTTOM_WORLD, APERTURE_DEPTH_WORLD};
    const Vector3 lowerRight{APERTURE_OUTER_EDGE_WORLD, APERTURE_BOTTOM_WORLD, APERTURE_DEPTH_WORLD};
    const Vector3 upperLeft{APERTURE_LEFT_WORLD, APERTURE_OUTER_EDGE_WORLD, APERTURE_DEPTH_WORLD};
    const Vector3 upperRight{APERTURE_OUTER_EDGE_WORLD, APERTURE_OUTER_EDGE_WORLD, APERTURE_DEPTH_WORLD};
    internal::ReferenceTriangle triangle;
    triangle.Positions[0] = lowerLeft;
    triangle.Positions[1] = lowerRight;
    triangle.Positions[2] = upperLeft;
    triangle.GeometricNormal = {0, 0, 1};
    triangle.Area =
        (APERTURE_OUTER_EDGE_WORLD - APERTURE_LEFT_WORLD) * (APERTURE_OUTER_EDGE_WORLD - APERTURE_BOTTOM_WORLD) * 0.5F;
    REQUIRE(outScene.Triangles.TryAdd(triangle) == true);
    triangle.Positions[0] = lowerRight;
    triangle.Positions[1] = upperRight;
    triangle.Positions[2] = upperLeft;
    REQUIRE(outScene.Triangles.TryAdd(triangle) == true);
    REQUIRE(internal::BuildReferenceBvh(outScene) == rhi::RasterStatus::Ready);
}

ComplexField ComputeDirectApertureField()
{
    constexpr float64 MASK_AXIS = LUDUS_WAVE_CONNECTION_MASK_AXIS;
    constexpr float64 TAIL_DEVIATIONS = LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS;
    constexpr float64 WAVELENGTH = WAVELENGTH_WORLD;
    const float64 sigmaSquaredWorld = APERTURE_DISTANCE_WORLD * WAVELENGTH / (2 * PI);
    const float64 sourceRadiusWorld = TAIL_DEVIATIONS * std::sqrt(sigmaSquaredWorld);
    const float64 halfWidthWorld = sourceRadiusWorld * std::sqrt(2.0);
    const float64 spacingWorld = 2 * halfWidthWorld / static_cast<float64>(GRID_AXIS);
    // For this isolated planar screen the first hit is at its depth. The production region spans two cone
    // radii from there. Its midplane is untruncated and parallel to the authored rectangle.
    const float64 apertureDepthWorld = static_cast<float64>(APERTURE_DEPTH_WORLD);
    const float64 screenWorld =
        apertureDepthWorld + sourceRadiusWorld * (1 + apertureDepthWorld / APERTURE_DISTANCE_WORLD);
    const ComplexField beamShape{1, screenWorld / APERTURE_DISTANCE_WORLD};
    ComplexGrid masked{};
    for (usize y = 0; y < GRID_AXIS; ++y)
    {
        const float64 centreYWorld = -halfWidthWorld + static_cast<float64>(y) * spacingWorld;
        for (usize x = 0; x < GRID_AXIS; ++x)
        {
            const float64 centreXWorld = -halfWidthWorld + static_cast<float64>(x) * spacingWorld;
            float64 openSamples = 0;
            for (uint32 sampleY = 0; sampleY < LUDUS_WAVE_CONNECTION_MASK_AXIS; ++sampleY)
            {
                for (uint32 sampleX = 0; sampleX < LUDUS_WAVE_CONNECTION_MASK_AXIS; ++sampleX)
                {
                    const float64 xWorld = centreXWorld + ((sampleX + 0.5) / MASK_AXIS - 0.5) * spacingWorld;
                    const float64 yWorld = centreYWorld + ((sampleY + 0.5) / MASK_AXIS - 0.5) * spacingWorld;
                    if (xWorld < static_cast<float64>(APERTURE_LEFT_WORLD) ||
                        yWorld < static_cast<float64>(APERTURE_BOTTOM_WORLD) ||
                        xWorld > static_cast<float64>(APERTURE_OUTER_EDGE_WORLD) ||
                        yWorld > static_cast<float64>(APERTURE_OUTER_EDGE_WORLD))
                    {
                        openSamples += 1;
                    }
                }
            }
            const float64 radiusSquaredWorld = centreXWorld * centreXWorld + centreYWorld * centreYWorld;
            const ComplexField gaussian =
                std::exp(-radiusSquaredWorld / (2 * sigmaSquaredWorld * beamShape)) / beamShape;
            masked[y * GRID_AXIS + x] = gaussian * (openSamples / (MASK_AXIS * MASK_AXIS));
        }
    }
    const float64 originalPower = ComputeGridPower(masked);
    const ComplexGrid received =
        PropagateDirect(masked, APERTURE_DISTANCE_WORLD - screenWorld, WAVELENGTH, halfWidthWorld);
    CHECK(std::abs(ComputeGridPower(received) - originalPower) <= CPU_FFT_TOLERANCE.Absolute * originalPower);
    // Divide by the analytic unobstructed receiver Gaussian (1 / (1 + i)).
    return received[RECEIVER_CELL] * ComplexField{1, 1};
}
} // namespace ludus::graphics::renderer::test
