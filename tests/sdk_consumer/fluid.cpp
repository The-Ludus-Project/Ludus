#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/physics/fluid/field.h>

#include <iostream>
#include <string_view>

namespace
{
namespace clockTime = ludus::foundation::time;
namespace math = ludus::foundation::math;
using ludus::foundation::float64;
using ludus::foundation::StaticArray;
using ludus::foundation::uint8;
using ludus::foundation::usize;
using namespace ludus::physics::fluid;

constexpr usize COARSE_WIDTH = 16;
constexpr usize COARSE_HEIGHT = 8;
constexpr usize FINE_WIDTH = 2 * COARSE_WIDTH;
constexpr usize FINE_HEIGHT = 2 * COARSE_HEIGHT;
constexpr usize CELL_CAPACITY = FINE_WIDTH * FINE_HEIGHT;
constexpr float64 LENGTH_X_METERS = 16.0;
constexpr float64 LENGTH_Y_METERS = 4.0;
constexpr float64 GRAVITY_METERS_PER_SECOND_SQUARED = 8.0;
constexpr float64 SHALLOW_DEPTH_METERS = 1.0;
constexpr float64 DEEP_DEPTH_METERS = 4.0;
constexpr float64 WAVE_AMPLITUDE_METERS = 0.005;
constexpr float64 SMALL_AMPLITUDE_METERS = 0.00125;
constexpr float64 MAX_STEP_SECONDS = 0.00625;
constexpr float64 DAMPED_PER_SECOND = 0.08;
constexpr float64 QUARTER_CYCLE = 0.25;
constexpr usize QUARTERS_PER_CYCLE = 4;
constexpr usize MEASURED_QUARTERS = 2 * QUARTERS_PER_CYCLE;
constexpr usize EXPECTED_CROSSINGS = MEASURED_QUARTERS / 2;
constexpr usize REPEATED_DESCENDING_CROSSING = 2;

constexpr float64 PERIOD_RELATIVE_TOLERANCE = 0.008;
constexpr float64 FIRST_CROSSING_TOLERANCE_CYCLES = 0.004;
constexpr float64 MAX_VOLUME_DRIFT_CUBIC_METERS = 1e-10;
constexpr float64 MINIMUM_DOMINANT_ENERGY_FRACTION = 0.95;
constexpr float64 MAX_UNDAMPED_ENERGY_DRIFT = 0.02;
constexpr float64 MAX_UNDAMPED_AMPLITUDE_CHANGE = 0.015;
constexpr float64 MIN_DAMPED_ENERGY_LOSS = 0.25;

enum class Axis : uint8
{
    X,
    Y
};

struct WaveCase final
{
    std::string_view Name;
    float64 DepthMeters;
    Axis ModeAxis = Axis::X;
    usize Width = COARSE_WIDTH;
    usize Height = COARSE_HEIGHT;
    usize StepRefinement = 1;
    float64 AmplitudeMeters = WAVE_AMPLITUDE_METERS;
    float64 DampingPerSecond = 0.0;
};

struct WaveResult final
{
    float64 PeriodSeconds = 0.0;
    float64 PhaseErrorCycles = 0.0;
    float64 AmplitudeLoss = 0.0;
    float64 MaxVolumeDriftCubicMeters = 0.0;
    float64 MatchedPhaseEnergyDrift = 0.0;
    float64 ElapsedEnergyDrift = 0.0;
    float64 MinimumDominantEnergyFraction = 1.0;
    float64 StepSeconds = 0.0;
};

struct Energy final
{
    float64 Potential = 0.0;
    float64 Kinetic = 0.0;

    [[nodiscard]] LUDUS_INLINE float64 GetTotal() const noexcept
    {
        return Potential + Kinetic;
    }
};

[[nodiscard]] Config MakeBasin(const WaveCase& wave) noexcept
{
    return
    {
        .Width = wave.Width,
        .Height = wave.Height,
        .HalfExtent = {0.5 * LENGTH_X_METERS, 0.5 * LENGTH_Y_METERS},
        .Depth = wave.DepthMeters,
        .Gravity = GRAVITY_METERS_PER_SECOND_SQUARED,
        .MaxSpeed = 2.0,
        .MomentumDamping = wave.DampingPerSecond,
    };
}

[[nodiscard]] Point GetSpacing(const Config& config) noexcept
{
    return {2.0 * config.HalfExtent.X / static_cast<float64>(config.Width),
            2.0 * config.HalfExtent.Y / static_cast<float64>(config.Height)};
}

[[nodiscard]] Point GetCellCenterWorld(const Config& config, Point spacing, usize x, usize y) noexcept
{
    return {(static_cast<float64>(x) + 0.5) * spacing.X - config.HalfExtent.X,
            (static_cast<float64>(y) + 0.5) * spacing.Y - config.HalfExtent.Y};
}

[[nodiscard]] bool AdvanceOnce(Field& inoutField, float64 seconds) noexcept
{
    StepInfo info;
    return inoutField.TryAdvance(seconds, info) == Status::Success && info.Substeps == 1 &&
           info.AdvancedSeconds == seconds;
}

// Thanks to Kass and Miller, "Rapid, Stable Fluid Dynamics for Computer
// Graphics", SIGGRAPH 1990, pp. 49–57, for the constant-depth wave limit.
// https://ohiostate.pressbooks.pub/app/uploads/sites/45/2017/09/kass-miller.pdf
// The closed-basin fundamental has wavelength 2L. Evaluate the basis at cell
// centers measured from the west/south wall, with no dependency on the solver.
[[nodiscard]] float64 GetAnalyticPeriod(const WaveCase& wave) noexcept
{
    const float64 lengthMeters = wave.ModeAxis == Axis::X ? LENGTH_X_METERS : LENGTH_Y_METERS;
    return 2.0 * lengthMeters / math::Sqrt(GRAVITY_METERS_PER_SECOND_SQUARED * wave.DepthMeters);
}

using ModeWeights = StaticArray<float64, FINE_WIDTH>;

struct SurfaceProjection final
{
    float64 Amplitude;
    float64 VolumeCubicMeters;
};

[[nodiscard]] SurfaceProjection ProjectMode(const Field& field,
                                            const WaveCase& wave,
                                            const ModeWeights& weights,
                                            float64 normalization,
                                            float64 cellArea) noexcept
{
    float64 projection = 0.0;
    float64 heightSum = 0.0;
    for (usize y = 0; y < wave.Height; ++y)
    {
        for (usize x = 0; x < wave.Width; ++x)
        {
            const float64 elevation = field.GetCell(x, y).Height;
            projection += elevation * weights[wave.ModeAxis == Axis::X ? x : y];
            heightSum += elevation;
        }
    }
    return {projection / normalization, heightSum * cellArea};
}

// Thanks to Mullen, Crane, Pavlov, Tong and Desbrun, "Energy-Preserving
// Integrators for Fluid Animation", ACM TOG 28(3), SIGGRAPH 2009, for the
// distinction between numerical losses and modeled damping.
// https://www.cs.cmu.edu/~kmcrane/Projects/EnergyPreservingFluid/
// For this linearized basin, integrate g*h^2/2 at cell centers and H*u^2/2
// or H*v^2/2 at the corresponding staggered faces, per unit density. Each has
// area dx*dy except wall faces (half area, zero normal velocity). Sampling at
// the face positions recovers the normal velocity without averaging faces.
[[nodiscard]] bool MeasureEnergy(const Field& field, const Config& config, Energy& outEnergy) noexcept
{
    Energy energy;
    const Point spacing = GetSpacing(config);
    for (usize y = 0; y < config.Height; ++y)
    {
        for (usize x = 0; x < config.Width; ++x)
        {
            const float64 elevation = field.GetCell(x, y).Height;
            energy.Potential += elevation * elevation;

            const Point positionWorld = GetCellCenterWorld(config, spacing, x, y);
            Sample sample;
            if (x > 0)
            {
                if (field.TrySample({positionWorld.X - 0.5 * spacing.X, positionWorld.Y}, sample) != Status::Success)
                {
                    return false;
                }
                energy.Kinetic += sample.VelocityX * sample.VelocityX;
            }
            if (y > 0)
            {
                if (field.TrySample({positionWorld.X, positionWorld.Y - 0.5 * spacing.Y}, sample) != Status::Success)
                {
                    return false;
                }
                energy.Kinetic += sample.VelocityY * sample.VelocityY;
            }
        }
    }
    const float64 halfCellArea = 0.5 * spacing.X * spacing.Y;
    outEnergy = {halfCellArea * config.Gravity * energy.Potential, halfCellArea * config.Depth * energy.Kinetic};
    return true;
}

[[nodiscard]] bool MeasureWave(const WaveCase& wave, WaveResult& outResult) noexcept
{
    const Config config = MakeBasin(wave);
    const bool isXAxis = wave.ModeAxis == Axis::X;
    const usize modeCells = isXAxis == true ? wave.Width : wave.Height;
    ModeWeights weights{};
    float64 weightSquares = 0.0;
    for (usize index = 0; index < modeCells; ++index)
    {
        const float64 wallFraction = (static_cast<float64>(index) + 0.5) / static_cast<float64>(modeCells);
        weights[index] = math::Cos(math::kPi * wallFraction);
        weightSquares += weights[index] * weights[index];
    }
    const float64 normalization = weightSquares * static_cast<float64>(isXAxis == true ? wave.Height : wave.Width);

    StaticArray<CellState, CELL_CAPACITY> initial{};
    for (usize y = 0; y < wave.Height; ++y)
    {
        for (usize x = 0; x < wave.Width; ++x)
        {
            initial[y * wave.Width + x].Height = wave.AmplitudeMeters * weights[isXAxis == true ? x : y];
        }
    }

    Field field;
    Energy initialEnergy;
    if (field.TryInitialize(config) != Status::Success ||
        field.TryReset({}, {initial.GetData(), wave.Width * wave.Height}) != Status::Success ||
        field.TrySetPressure({}) != Status::Success || MeasureEnergy(field, config, initialEnergy) == false ||
        initialEnergy.Kinetic != 0.0 || initialEnergy.Potential <= 0.0)
    {
        std::cout << wave.Name << " failed to initialize the quiescent standing wave\n";
        return false;
    }
    const Point spacing = GetSpacing(config);
    const float64 cellArea = spacing.X * spacing.Y;
    const SurfaceProjection initialSurface = ProjectMode(field, wave, weights, normalization, cellArea);
    const float64 quarterSeconds = QUARTER_CYCLE * GetAnalyticPeriod(wave);
    const usize stepsPerQuarter =
        static_cast<usize>(math::Ceil(quarterSeconds / MAX_STEP_SECONDS)) * wave.StepRefinement;
    const float64 stepSeconds = quarterSeconds / static_cast<float64>(stepsPerQuarter);
    StaticArray<float64, EXPECTED_CROSSINGS> crossingSeconds{};
    StaticArray<float64, EXPECTED_CROSSINGS> crossingEnergy{};
    usize crossings = 0;
    float64 previousAmplitude = initialSurface.Amplitude;
    float64 returningCrest = 0.0;
    float64 lastEnergy = 0.0;
    WaveResult result;
    result.StepSeconds = stepSeconds;

    for (usize quarter = 0; quarter < MEASURED_QUARTERS; ++quarter)
    {
        for (usize step = 0; step < stepsPerQuarter; ++step)
        {
            const float64 beforeSeconds = static_cast<float64>(quarter * stepsPerQuarter + step) * stepSeconds;
            if (AdvanceOnce(field, stepSeconds) == false)
            {
                std::cout << wave.Name << " expected one substep at elapsed_s=" << beforeSeconds << '\n';
                return false;
            }
            const SurfaceProjection surface = ProjectMode(field, wave, weights, normalization, cellArea);
            const float64 amplitude = surface.Amplitude;
            if ((previousAmplitude > 0.0 && amplitude <= 0.0) || (previousAmplitude < 0.0 && amplitude >= 0.0))
            {
                Energy energy;
                if (crossings == EXPECTED_CROSSINGS || MeasureEnergy(field, config, energy) == false)
                {
                    std::cout << wave.Name
                              << " unexpected zero crossing or unavailable face sample at elapsed_s=" << beforeSeconds
                              << '\n';
                    return false;
                }
                crossingSeconds[crossings] =
                    beforeSeconds + stepSeconds * previousAmplitude / (previousAmplitude - amplitude);
                crossingEnergy[crossings] = energy.GetTotal();
                ++crossings;
            }
            previousAmplitude = amplitude;
            if (quarter == QUARTERS_PER_CYCLE - 1 || quarter == QUARTERS_PER_CYCLE)
            {
                returningCrest = math::Max(returningCrest, amplitude);
            }
            result.MaxVolumeDriftCubicMeters =
                math::Max(result.MaxVolumeDriftCubicMeters,
                          math::Abs(surface.VolumeCubicMeters - initialSurface.VolumeCubicMeters));
        }

        Energy energy;
        if (MeasureEnergy(field, config, energy) == false || energy.GetTotal() <= 0.0)
        {
            std::cout << wave.Name << " unavailable energy at quarter=" << quarter + 1 << '\n';
            return false;
        }
        lastEnergy = energy.GetTotal();
        const float64 dominantEnergy = quarter % 2 == 0 ? energy.Kinetic : energy.Potential;
        result.MinimumDominantEnergyFraction =
            math::Min(result.MinimumDominantEnergyFraction, dominantEnergy / lastEnergy);
    }
    if (crossings != EXPECTED_CROSSINGS || crossingEnergy[0] <= 0.0)
    {
        std::cout << wave.Name << " expected " << EXPECTED_CROSSINGS << " zero crossings, observed " << crossings
                  << '\n';
        return false;
    }
    result.PeriodSeconds = 0.5 * ((crossingSeconds[REPEATED_DESCENDING_CROSSING] - crossingSeconds[0]) +
                                  (crossingSeconds[EXPECTED_CROSSINGS - 1] - crossingSeconds[1]));
    result.PhaseErrorCycles = crossingSeconds[0] / GetAnalyticPeriod(wave) - QUARTER_CYCLE;
    result.AmplitudeLoss = 1.0 - returningCrest / wave.AmplitudeMeters;
    result.MatchedPhaseEnergyDrift = crossingEnergy[REPEATED_DESCENDING_CROSSING] / crossingEnergy[0] - 1.0;
    result.ElapsedEnergyDrift = lastEnergy / initialEnergy.GetTotal() - 1.0;
    outResult = result;
    return true;
}

[[nodiscard]] bool CheckWave(const WaveCase& wave, const WaveResult& result) noexcept
{
    const float64 expectedPeriodSeconds = GetAnalyticPeriod(wave);
    const float64 periodError = result.PeriodSeconds / expectedPeriodSeconds - 1.0;
    const bool isUndamped = wave.DampingPerSecond == 0.0;
    const bool hasExpectedTiming =
        isUndamped == false || (math::Abs(periodError) <= PERIOD_RELATIVE_TOLERANCE &&
                                math::Abs(result.PhaseErrorCycles) <= FIRST_CROSSING_TOLERANCE_CYCLES);
    const bool hasExpectedEnergyDrift =
        isUndamped == true
            ? math::Abs(result.MatchedPhaseEnergyDrift) <= MAX_UNDAMPED_ENERGY_DRIFT &&
                  math::Abs(result.ElapsedEnergyDrift) <= MAX_UNDAMPED_ENERGY_DRIFT
            : result.MatchedPhaseEnergyDrift < 0.0 && result.ElapsedEnergyDrift <= -MIN_DAMPED_ENERGY_LOSS;
    const bool hasExpectedAmplitude = isUndamped == true
                                          ? math::Abs(result.AmplitudeLoss) <= MAX_UNDAMPED_AMPLITUDE_CHANGE
                                          : result.AmplitudeLoss > 0.0 && result.AmplitudeLoss < 1.0;
    const bool isPassing = hasExpectedTiming == true &&
                           result.MaxVolumeDriftCubicMeters <= MAX_VOLUME_DRIFT_CUBIC_METERS &&
                           result.MinimumDominantEnergyFraction >= MINIMUM_DOMINANT_ENERGY_FRACTION &&
                           hasExpectedAmplitude == true && hasExpectedEnergyDrift == true;
    std::cout << "fluid-wave " << wave.Name << " grid=" << wave.Width << 'x' << wave.Height
              << " depth_m=" << wave.DepthMeters << " amplitude_m=" << wave.AmplitudeMeters
              << " step_s=" << result.StepSeconds << " damping_per_s=" << wave.DampingPerSecond
              << " period_s=" << result.PeriodSeconds << " expected_s=" << expectedPeriodSeconds
              << " period_relative_error=" << periodError << " phase_error_cycles=" << result.PhaseErrorCycles
              << " amplitude_loss=" << result.AmplitudeLoss << " volume_drift_m3=" << result.MaxVolumeDriftCubicMeters
              << " energy_drift_matched_phase=" << result.MatchedPhaseEnergyDrift
              << " energy_drift_at_2T=" << result.ElapsedEnergyDrift
              << " min_dominant_energy_fraction=" << result.MinimumDominantEnergyFraction
              << " result=" << (isPassing == true ? "pass" : "FAIL") << '\n';
    return isPassing;
}

[[nodiscard]] bool CheckDepthRatio(std::string_view name, const WaveResult& shallow, const WaveResult& deep) noexcept
{
    const float64 expectedRatio = math::Sqrt(DEEP_DEPTH_METERS / SHALLOW_DEPTH_METERS);
    const float64 ratio = shallow.PeriodSeconds / deep.PeriodSeconds;
    const float64 ratioError = ratio / expectedRatio - 1.0;
    const bool isPassing = math::Abs(ratioError) <= PERIOD_RELATIVE_TOLERANCE;
    std::cout << "fluid-depth-ratio " << name << " ratio=" << ratio << " expected=" << expectedRatio
              << " relative_error=" << ratioError << " result=" << (isPassing == true ? "pass" : "FAIL") << '\n';
    return isPassing;
}

// Thanks to Clune and Rood, "Software Testing and Verification in Climate Model
// Development", IEEE Software 28(6), and Salari and Knupp, "Code Verification
// by the Method of Manufactured Solutions", SAND2000-1444, for isolating a
// numerical operator with an independently prescribed field and forcing.
// https://ntrs.nasa.gov/citations/20110015506
// https://doi.org/10.2172/759450
[[nodiscard]] bool CheckPressureBalance() noexcept
{
    constexpr float64 SLOPE_X = 0.002;
    constexpr float64 SLOPE_Y = -0.003;
    constexpr float64 BALANCE_TOLERANCE_METERS = 1e-12;
    constexpr float64 VELOCITY_TOLERANCE_METERS_PER_SECOND = 1e-12;

    const Config config = MakeBasin({"pressure", SHALLOW_DEPTH_METERS});
    const Point spacing = GetSpacing(config);
    StaticArray<CellState, CELL_CAPACITY> initial{};
    StaticArray<float64, CELL_CAPACITY> pressure{};
    const usize cellCount = config.Width * config.Height;
    for (usize y = 0; y < config.Height; ++y)
    {
        for (usize x = 0; x < config.Width; ++x)
        {
            const usize index = y * config.Width + x;
            const Point positionWorld = GetCellCenterWorld(config, spacing, x, y);
            initial[index].Height = SLOPE_X * positionWorld.X + SLOPE_Y * positionWorld.Y;
            pressure[index] = -GRAVITY_METERS_PER_SECOND_SQUARED * initial[index].Height;
        }
    }

    Field field;
    if (field.TryInitialize(config) != Status::Success)
    {
        std::cout << "fluid-pressure basin initialization failed\n";
        return false;
    }
    for (const bool isBalanced : {true, false})
    {
        const std::string_view name = isBalanced == true ? "balanced" : "released";
        if (field.TryReset({}, {initial.GetData(), cellCount}) != Status::Success ||
            (isBalanced == true ? field.TrySetPressure({pressure.GetData(), cellCount}) : field.TrySetPressure({})) !=
                Status::Success ||
            AdvanceOnce(field, MAX_STEP_SECONDS) == false)
        {
            std::cout << "fluid-pressure " << name << " expected one admitted substep\n";
            return false;
        }
        const float64 expectedX =
            isBalanced == true ? 0.0 : -GRAVITY_METERS_PER_SECOND_SQUARED * SLOPE_X * MAX_STEP_SECONDS;
        const float64 expectedY =
            isBalanced == true ? 0.0 : -GRAVITY_METERS_PER_SECOND_SQUARED * SLOPE_Y * MAX_STEP_SECONDS;
        float64 maxHeightError = 0.0;
        float64 maxVelocityXError = 0.0;
        float64 maxVelocityYError = 0.0;
        for (usize y = 0; y < config.Height; ++y)
        {
            for (usize x = 0; x < config.Width; ++x)
            {
                if (isBalanced == true)
                {
                    const float64 expected = initial[y * config.Width + x].Height;
                    const float64 actual = field.GetCell(x, y).Height;
                    const float64 error = math::Abs(actual - expected);
                    if (math::IsFinite(error) == false || error > BALANCE_TOLERANCE_METERS)
                    {
                        std::cout << "fluid-pressure " << name << " elevation_m at (" << x << ',' << y
                                  << ") expected=" << expected << " observed=" << actual << '\n';
                        return false;
                    }
                    maxHeightError = math::Max(maxHeightError, error);
                }
                if (x == 0 || x + 1 == config.Width || y == 0 || y + 1 == config.Height)
                {
                    continue;
                }
                Sample sample;
                if (field.TrySample(GetCellCenterWorld(config, spacing, x, y), sample) != Status::Success)
                {
                    std::cout << "fluid-pressure " << name << " sample failed at (" << x << ',' << y << ")\n";
                    return false;
                }
                const float64 errorX = math::Abs(sample.VelocityX - expectedX);
                const float64 errorY = math::Abs(sample.VelocityY - expectedY);
                if (math::IsFinite(errorX) == false || errorX > VELOCITY_TOLERANCE_METERS_PER_SECOND)
                {
                    std::cout << "fluid-pressure " << name << " velocity_x_m/s at (" << x << ',' << y
                              << ") expected=" << expectedX << " observed=" << sample.VelocityX << '\n';
                    return false;
                }
                if (math::IsFinite(errorY) == false || errorY > VELOCITY_TOLERANCE_METERS_PER_SECOND)
                {
                    std::cout << "fluid-pressure " << name << " velocity_y_m/s at (" << x << ',' << y
                              << ") expected=" << expectedY << " observed=" << sample.VelocityY << '\n';
                    return false;
                }
                maxVelocityXError = math::Max(maxVelocityXError, errorX);
                maxVelocityYError = math::Max(maxVelocityYError, errorY);
            }
        }
        std::cout << "fluid-pressure " << name << " substeps=1 expected_velocity_x_m/s=" << expectedX
                  << " expected_velocity_y_m/s=" << expectedY << " max_velocity_x_error_m/s=" << maxVelocityXError
                  << " max_velocity_y_error_m/s=" << maxVelocityYError;
        if (isBalanced == true)
        {
            std::cout << " max_elevation_error_m=" << maxHeightError;
        }
        std::cout << " result=pass\n";
    }
    return true;
}

[[nodiscard]] bool CheckStandingWaves() noexcept
{
    constexpr usize COARSE_SHALLOW = 0;
    constexpr usize COARSE_DEEP = 1;
    constexpr usize FINE_SHALLOW = 2;
    constexpr usize FINE_DEEP = 3;
    constexpr usize CASE_COUNT = 8;
    const StaticArray<WaveCase, CASE_COUNT> waves = {
        WaveCase{"x-coarse-shallow", SHALLOW_DEPTH_METERS},
        WaveCase{"x-coarse-deep", DEEP_DEPTH_METERS},
        WaveCase{"x-fine-shallow", SHALLOW_DEPTH_METERS, Axis::X, FINE_WIDTH, FINE_HEIGHT},
        WaveCase{"x-fine-deep", DEEP_DEPTH_METERS, Axis::X, FINE_WIDTH, FINE_HEIGHT},
        WaveCase{"y-fine-shallow", SHALLOW_DEPTH_METERS, Axis::Y, FINE_WIDTH, FINE_HEIGHT},
        WaveCase{"x-half-step", SHALLOW_DEPTH_METERS, Axis::X, COARSE_WIDTH, COARSE_HEIGHT, 2},
        WaveCase{"x-small-amplitude",
                 SHALLOW_DEPTH_METERS,
                 Axis::X,
                 COARSE_WIDTH,
                 COARSE_HEIGHT,
                 1,
                 SMALL_AMPLITUDE_METERS},
        WaveCase{"x-damped",
                 SHALLOW_DEPTH_METERS,
                 Axis::X,
                 COARSE_WIDTH,
                 COARSE_HEIGHT,
                 1,
                 WAVE_AMPLITUDE_METERS,
                 DAMPED_PER_SECOND},
    };
    StaticArray<WaveResult, CASE_COUNT> results{};
    bool isPassing = true;
    for (usize index = 0; index < CASE_COUNT; ++index)
    {
        const WaveCase& wave = waves[index];
        isPassing &= MeasureWave(wave, results[index]) && CheckWave(wave, results[index]);
    }
    if (isPassing == false)
    {
        return false;
    }
    const bool isCoarseRatioPassing = CheckDepthRatio("coarse", results[COARSE_SHALLOW], results[COARSE_DEEP]);
    const bool isFineRatioPassing = CheckDepthRatio("fine", results[FINE_SHALLOW], results[FINE_DEEP]);
    return isCoarseRatioPassing == true && isFineRatioPassing == true;
}

constexpr float64 DEPTH_TOLERANCE = 1e-12;

[[nodiscard]] bool CheckExchange() noexcept
{
    Config config = MakeBasin({"exchange", SHALLOW_DEPTH_METERS});
    config.MinimumDepth = 0.5;
    config.MaxSubsteps = 1;
    Field field;
    StepInfo info;
    constexpr float64 REQUEST_SECONDS = 0.25;
    const BoundaryFace zero{BoundarySide::West, 0, 1.0, 0.0};
    if (field.TryInitialize(config) != Status::Success || field.TrySetBoundaryFaces({&zero, 1}) != Status::Success ||
        field.TryAdvance(REQUEST_SECONDS, info) != Status::Success || info.Substeps != 0 ||
        info.RequestedInflow != 0.0 || info.RealizedOutflow != 0.0 || field.IsActive() == true)
    {
        return false;
    }

    // A 1 m wide south source and a 0.5 m wide east sink. Only one CFL step may run.
    const StaticArray<BoundaryFace, 2> faces = {
        BoundaryFace{BoundarySide::South, 0, 2.0, -0.5},
        BoundaryFace{BoundarySide::East, 1, 1.0, 1.0},
    };
    const BoundaryFace invalid{BoundarySide::North, config.Width, 1.0, 1.0};
    float64 limit = 0.0;
    if (field.TrySetBoundaryFaces(faces) != Status::Success ||
        field.TrySetBoundaryFaces({&invalid, 1}) != Status::InvalidArgument ||
        field.TryGetStepLimit(limit) != Status::Success ||
        field.TryAdvance(REQUEST_SECONDS, info) != Status::WorkLimit || info.AdvancedSeconds != limit ||
        info.Substeps != 1 || info.RequestedInflow != limit || info.RealizedInflow != limit ||
        info.RequestedOutflow != 0.5 * limit || info.RealizedOutflow != 0.5 * limit ||
        math::Abs(field.GetDiagnostics().IntegratedHeight - 0.5 * limit) > MAX_VOLUME_DRIFT_CUBIC_METERS)
    {
        return false;
    }

    // Two exits share a corner donor. Uniform initial depth removes all interior pressure gradients.
    constexpr float64 RESERVE = 0.001;
    constexpr float64 CELL_AREA = 0.5;
    StaticArray<CellState, COARSE_WIDTH * COARSE_HEIGHT> cells{};
    for (CellState& cell : cells)
    {
        cell.Height = config.MinimumDepth + RESERVE - config.Depth;
    }
    const StaticArray<BoundaryFace, 2> exits = {
        BoundaryFace{BoundarySide::North, 0, 1.0, 1.0},
        BoundaryFace{BoundarySide::West, config.Height - 1, 1.0, 1.0},
    };
    if (field.TryReset({}, cells) != Status::Success || field.TrySetBoundaryFaces(exits) != Status::Success)
    {
        return false;
    }
    const float64 before = field.GetDiagnostics().IntegratedHeight;
    if (field.TryAdvance(MAX_STEP_SECONDS, info) != Status::Success)
    {
        return false;
    }
    const Diagnostics after = field.GetDiagnostics();
    constexpr float64 TOTAL_WIDTH = 1.5;
    std::cout << "fluid-limited requested_m3=" << info.RequestedOutflow << " realized_m3=" << info.RealizedOutflow
              << " min_depth_m=" << after.MinDepth << '\n';
    return math::Abs(info.RequestedOutflow - TOTAL_WIDTH * MAX_STEP_SECONDS) < MAX_VOLUME_DRIFT_CUBIC_METERS &&
           math::Abs(info.RealizedOutflow - RESERVE * CELL_AREA) < MAX_VOLUME_DRIFT_CUBIC_METERS &&
           math::Abs(after.IntegratedHeight - before + info.RealizedOutflow) < MAX_VOLUME_DRIFT_CUBIC_METERS &&
           math::Abs(after.MinDepth - config.MinimumDepth) < DEPTH_TOLERANCE;
}

constexpr float64 CURRENT = 0.5;
constexpr float64 CHANNEL_GRAVITY = 4.0;
constexpr float64 WAVE_SPEED = 2.0;
constexpr float64 PULSE_WIDTH = 0.85;
constexpr usize MARKER_SECONDS = 4;
constexpr usize PULSE_SECONDS = 8;
constexpr float64 GAUGE_X = 4.0;
constexpr float64 MARKER_TOLERANCE = 0.01;
constexpr float64 MAX_PULSE_HEIGHT = 0.02;
constexpr float64 MIN_INCIDENT_FRACTION = 0.5;
constexpr float64 MAX_RETURN_RATIO = 1.8;
constexpr usize BASE_STEPS_PER_SECOND = 80;
constexpr usize CHANNEL_HEIGHT = 8;
constexpr usize CHANNEL_WIDTH = 32;

[[nodiscard]] float64 GetPulse(float64 x) noexcept
{
    return WAVE_AMPLITUDE_METERS * math::Exp(-0.5 * x * x / (PULSE_WIDTH * PULSE_WIDTH));
}

[[nodiscard]] bool CheckChannel(const Config& config, usize stepsPerSecond, bool hasPulse) noexcept
{
    const Point spacing = GetSpacing(config);
    const usize width = config.Width;
    const usize height = config.Height;
    ludus::foundation::Array<CellState> cells(width * height);
    ludus::foundation::Array<float64> u((width + 1) * height);
    ludus::foundation::Array<float64> v(width * (height + 1));
    ludus::foundation::Array<BoundaryFace> faces(2 * height);
    for (usize y = 0; y < height; ++y)
    {
        faces[2 * y] = {BoundarySide::West, y, config.Depth, -CURRENT};
        faces[2 * y + 1] = {BoundarySide::East, y, config.Depth, CURRENT};
        for (usize x = 0; x <= width; ++x)
        {
            const float64 position = static_cast<float64>(x) * spacing.X - config.HalfExtent.X;
            const float64 perturbation = hasPulse == true ? WAVE_SPEED * GetPulse(position) / config.Depth : 0.0;
            u[y * (width + 1) + x] = CURRENT + perturbation;
            if (x < width && hasPulse == true)
            {
                cells[y * width + x].Height = GetPulse(position + 0.5 * spacing.X);
            }
        }
    }
    const usize markerRow = height / 2;
    const usize markerColumn = width / 2;
    if (hasPulse == false)
    {
        cells[markerRow * width + markerColumn].Foam = 1.0;
    }
    Field field;
    if (field.TryInitialize(config) != Status::Success || field.TryReset({}, cells) != Status::Success ||
        field.TrySetBoundaryFaces(faces) != Status::Success || field.TrySetVelocity(u, v) != Status::Success)
    {
        return false;
    }
    const float64 initialVolume = field.GetDiagnostics().IntegratedHeight;
    const float64 dt = 1.0 / static_cast<float64>(stepsPerSecond);
    const usize steps = stepsPerSecond * (hasPulse == true ? PULSE_SECONDS : MARKER_SECONDS);
    float64 incident = 0.0;
    float64 reflected = 0.0;
    float64 minimum = config.Depth;
    float64 maximum = config.Depth;
    float64 inflow = 0.0;
    float64 outflow = 0.0;
    float64 maxResidual = 0.0;
    ludus::foundation::uint64 ticks = 0;
    for (usize step = 0; step < steps; ++step)
    {
        StepInfo info;
        const ludus::foundation::uint64 start = clockTime::NowTicks();
        const Status status = field.TryAdvance(dt, info);
        ticks += clockTime::NowTicks() - start;
        const float64 expected = CURRENT * config.Depth * LENGTH_Y_METERS * dt;
        if (status != Status::Success || info.Substeps != 1 ||
            math::Abs(info.RequestedInflow - expected) > MAX_VOLUME_DRIFT_CUBIC_METERS ||
            math::Abs(info.RequestedOutflow - expected) > MAX_VOLUME_DRIFT_CUBIC_METERS ||
            info.RealizedInflow != info.RequestedInflow || info.RealizedOutflow != info.RequestedOutflow)
        {
            return false;
        }
        inflow += info.RealizedInflow;
        outflow += info.RealizedOutflow;
        float64 volume = 0.0;
        for (usize y = 0; y < height; ++y)
        {
            for (usize x = 0; x < width; ++x)
            {
                const float64 elevation = field.GetCell(x, y).Height;
                if (math::IsFinite(elevation) == false)
                {
                    return false;
                }
                volume += elevation * spacing.X * spacing.Y;
                minimum = math::Min(minimum, config.Depth + elevation);
                maximum = math::Max(maximum, config.Depth + elevation);
            }
        }
        maxResidual = math::Max(maxResidual, math::Abs(volume - initialVolume - (inflow - outflow)));
        Sample gauge;
        if (field.TrySample({GAUGE_X, 0.0}, gauge) != Status::Success)
        {
            return false;
        }
        // Incident peak near 1.6 s, first outlet return near 5.87 s. Stop before an inlet round trip.
        if (step < steps / 2)
        {
            incident = math::Max(incident, math::Abs(gauge.Height));
        }
        else
        {
            reflected = math::Max(reflected, math::Abs(gauge.Height));
        }
    }
    const float64 microseconds = static_cast<float64>(ticks) / static_cast<float64>(steps) /
                                 static_cast<float64>(clockTime::NANOSECONDS_PER_MICROSECOND);
    std::cout << "fluid-channel width=" << width << " dt_s=" << dt << " us/step=" << microseconds
              << " min_depth_m=" << minimum << " max_depth_m=" << maximum << " in_m3=" << inflow
              << " out_m3=" << outflow << " max_residual_m3=" << maxResidual;
    const bool isConserved = maxResidual <= MAX_VOLUME_DRIFT_CUBIC_METERS;
    if (hasPulse == true)
    {
        std::cout << " incident_m=" << incident << " reflected_m=" << reflected << '\n';
        return isConserved == true && minimum >= config.Depth - MAX_PULSE_HEIGHT &&
               maximum <= config.Depth + MAX_PULSE_HEIGHT &&
               incident >= MIN_INCIDENT_FRACTION * WAVE_AMPLITUDE_METERS && reflected <= MAX_RETURN_RATIO * incident;
    }
    float64 mass = 0.0;
    float64 moment = 0.0;
    for (usize x = 0; x < width; ++x)
    {
        const float64 foam = field.GetCell(x, markerRow).Foam;
        mass += foam;
        moment += foam * (static_cast<float64>(x) - static_cast<float64>(markerColumn)) * spacing.X;
    }
    const float64 travel = mass > 0.0 ? moment / mass : 0.0;
    std::cout << " travel_m=" << travel << '\n';
    return isConserved == true &&
           math::Abs(travel - CURRENT * static_cast<float64>(MARKER_SECONDS)) <= MARKER_TOLERANCE &&
           minimum >= config.Depth - DEPTH_TOLERANCE && maximum <= config.Depth + DEPTH_TOLERANCE;
}

[[nodiscard]] bool CheckChannels() noexcept
{
    for (usize refinement = 1; refinement <= 2; ++refinement)
    {
        Config config = MakeBasin({"channel", SHALLOW_DEPTH_METERS});
        config.Width = CHANNEL_WIDTH * refinement;
        config.Height = CHANNEL_HEIGHT * refinement;
        config.Gravity = CHANNEL_GRAVITY;
        config.FoamDecay = 0.0;
        for (usize stepRefinement = 1; stepRefinement <= 2; ++stepRefinement)
        {
            const usize stepsPerSecond = BASE_STEPS_PER_SECOND * stepRefinement;
            if (CheckChannel(config, stepsPerSecond, false) == false ||
                CheckChannel(config, stepsPerSecond, true) == false)
            {
                return false;
            }
        }
    }
    return true;
}
} // namespace

bool ExerciseInstalledFluid() noexcept
{
    Field field;
    if (field.TryInitialize({}) != Status::Success || field.TryAddStroke({{-10, 0}, {10, 0}}) != Status::Success)
    {
        return false;
    }
    constexpr float64 FRAME_SECONDS = 1.0 / 60.0;
    constexpr float64 STROKE_VOLUME_TOLERANCE_CUBIC_METERS = 1e-9;
    StepInfo info;
    Sample sample;
    if (field.TryAdvance(FRAME_SECONDS, info) != Status::Success || field.TrySample({}, sample) != Status::Success)
    {
        return false;
    }
    const Diagnostics diagnostics = field.GetDiagnostics();
    const bool isStrokePassing = info.AdvancedSeconds == FRAME_SECONDS && sample.VelocityX > 0.0 &&
                                 diagnostics.MaxHeight > 0.0 &&
                                 math::Abs(diagnostics.IntegratedHeight) < STROKE_VOLUME_TOLERANCE_CUBIC_METERS;
    constexpr std::streamsize EVIDENCE_PRECISION = 9;
    const std::streamsize previousPrecision = std::cout.precision(EVIDENCE_PRECISION);
    const bool isWavePassing = CheckStandingWaves();
    const bool isPressurePassing = CheckPressureBalance();
    const bool isExchangePassing = CheckExchange();
    if (isExchangePassing == false)
    {
        std::cout << "fluid-exchange failed zero, partial or limited volume check\n";
    }
    const bool isChannelPassing = CheckChannels();
    std::cout.precision(previousPrecision);
    return isStrokePassing == true && isWavePassing == true && isPressurePassing == true && isExchangePassing == true &&
           isChannelPassing == true;
}
