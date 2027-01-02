// The birefringent plate of polarimetric wave tracing (src/wave_polarization.cpp, issue #2960) against binary64
// references that share no code with it (birefringent_plate_reference.h): the uniaxial normal modes by bisection, the
// polariscope by Jones vectors, and the analytic control of Steinberg, "Analytic Spectral Integration of
// Birefringence-Induced Iridescence" (EGSR 2019), Section 5: a plate between two polarizers, whose spectral band
// integrals in closed form match dense wavelength quadrature. polarimetric-wave-tracing.md, "Birefringent plate",
// records the model and these results.
#include "../src/internal/wave_polarization.h"
#include "birefringent_plate_reference.h"
#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>

namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace internal = ludus::graphics::renderer::internal;
namespace reference = birefringent_plate_test;

constexpr float64 RADIANS_PER_DEGREE = math::kPi / 180;
/// Quartz (n_o 1.544, n_e 1.553) and calcite (n_o 1.658, n_e 1.486) at 589 nm.
constexpr float64 QUARTZ_ORDINARY_INDEX = 1.544;
constexpr float64 QUARTZ_EXTRAORDINARY_INDEX = 1.553;
constexpr float64 CALCITE_ORDINARY_INDEX = 1.658;
constexpr float64 CALCITE_EXTRAORDINARY_INDEX = 1.486;
/// Difference of the binary32 normal-mode components from the bisection reference, in units of the vacuum
/// wavenumber: a few binary32 roundings of the indices' squares.
constexpr float64 NORMAL_MODE_TOLERANCE = 2e-6;
/// Measured fraction tolerance of the binary32 polariscope against the Jones reference.
constexpr float64 MEASUREMENT_TOLERANCE = 2e-5;
/// Largest analytic-versus-dense difference of a band integral, relative to the band's integral of unpolarized
/// light: the residual of the fourth-order phase expansion (polarimetric-wave-tracing.md, "Birefringent plate").
constexpr float64 ANALYTIC_TOLERANCE = 5e-4;
/// Dense quadrature: Simpson intervals of 0.1 nm over 250-1050 nm, beyond every lobe's sixth deviation; the
/// shortest interference period at the largest optical path difference here is about 8 nm.
constexpr float64 DENSE_FIRST_NANOMETERS = 250;
constexpr float64 DENSE_LAST_NANOMETERS = 1050;
constexpr usize DENSE_INTERVALS = 8000;

math::Vector3d MakeUnit(float64 x, float64 y, float64 z) noexcept
{
    const float64 length = math::Sqrt(x * x + y * y + z * z);
    return {x / length, y / length, z / length};
}
math::Vector3 Narrow(math::Vector3d value) noexcept
{
    return {static_cast<float32>(value.X), static_cast<float32>(value.Y), static_cast<float32>(value.Z)};
}
math::Vector2 NarrowIndices(float64 ordinaryIndex, float64 extraordinaryIndex) noexcept
{
    return {static_cast<float32>(ordinaryIndex), static_cast<float32>(extraordinaryIndex)};
}
/// An optic axis at azimuth `degrees` from x in the plate's xy plane, tilted by `tiltDegrees` toward its normal +z.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): azimuth, then tilt.
math::Vector3d MakeOpticAxis(float64 degrees, float64 tiltDegrees) noexcept
{
    const float64 azimuth = degrees * RADIANS_PER_DEGREE;
    const float64 tilt = tiltDegrees * RADIANS_PER_DEGREE;
    return {math::Cos(azimuth) * math::Cos(tilt), math::Sin(azimuth) * math::Cos(tilt), math::Sin(tilt)};
}
/// A linear polarizer's axis at `degrees` from x, across +z.
math::Vector3d MakePolarizerAxis(float64 degrees) noexcept
{
    const float64 angle = degrees * RADIANS_PER_DEGREE;
    return {math::Cos(angle), math::Sin(angle), 0};
}
/// The binary32 polariscope: the analyzer's measurement scattered backward through the plate, then measured against
/// light that passed the polarizer.
// NOLINTBEGIN(bugprone-easily-swappable-parameters): light passes the polarizer, then the analyzer.
float64 MeasurePolariscope(math::Vector3d propagation,
                           math::Vector3d polarizerAxis,
                           math::Vector3d analyzerAxis,
                           math::Vector3d opticAxis,
                           math::Vector2 indices,
                           float64 wavenumberThickness) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    internal::WavePolarization state =
        internal::MakeWaveSensorPolarization(Narrow(propagation), Narrow(analyzerAxis), true);
    internal::ApplyWaveBirefringentPlate(state,
                                         {0, 0, 1},
                                         Narrow(opticAxis),
                                         indices,
                                         static_cast<float32>(wavenumberThickness));
    return static_cast<float64>(internal::MeasureWaveLinearPolarizer(state, Narrow(polarizerAxis)));
}
float64 MeasureElapsedSeconds(time::Timestamp start) noexcept
{
    time::Duration elapsed{};
    if (time::TryElapsed(start, time::Now(), elapsed) != time::TimeStatus::Ok)
    {
        return 0;
    }
    return time::ToSeconds(elapsed);
}
} // namespace

TEST_CASE("A birefringent plate's retardance matches the uniaxial normal modes",
          "[renderer][wave-polarization][birefringent-plate]")
{
    struct Material final
    {
        float64 Ordinary = 1;
        float64 Extraordinary = 1;
    };
    constexpr Material MATERIALS[]{
        {QUARTZ_ORDINARY_INDEX, QUARTZ_EXTRAORDINARY_INDEX},
        {CALCITE_ORDINARY_INDEX, CALCITE_EXTRAORDINARY_INDEX},
        {QUARTZ_ORDINARY_INDEX, QUARTZ_ORDINARY_INDEX},
    };
    const math::Vector3d normal{0, 0, 1};
    const math::Vector3d propagations[]{
        MakeUnit(0, 0, 1),
        MakeUnit(0.3, -0.2, 1),
        MakeUnit(-0.9, 0.4, 0.5),
        MakeUnit(0.2, 0.7, -0.4),
    };
    constexpr float64 AXIS_AZIMUTHS_DEGREES[]{0, 22.5, 45, 67.5, 130};
    constexpr float64 AXIS_TILTS_DEGREES[]{0, 30, -55, 90};
    for (const Material& material : MATERIALS)
    {
        for (const math::Vector3d& propagation : propagations)
        {
            for (const float64 azimuth : AXIS_AZIMUTHS_DEGREES)
            {
                for (const float64 tilt : AXIS_TILTS_DEGREES)
                {
                    CAPTURE(material.Ordinary, material.Extraordinary, propagation.X, propagation.Y, azimuth, tilt);
                    const math::Vector3d axis = MakeOpticAxis(azimuth, tilt);
                    const reference::NormalModes modes = reference::ComputeReferenceNormalModes(propagation,
                                                                                                normal,
                                                                                                axis,
                                                                                                material.Ordinary,
                                                                                                material.Extraordinary);
                    // A unit wavenumber thickness returns the normal components' difference itself.
                    const float64 retardance = static_cast<float64>(
                        internal::ComputeWavePlateRetardance(Narrow(propagation),
                                                             Narrow(normal),
                                                             Narrow(axis),
                                                             NarrowIndices(material.Ordinary, material.Extraordinary),
                                                             1));
                    CHECK(math::Abs(retardance - (modes.Extraordinary - modes.Ordinary)) <= NORMAL_MODE_TOLERANCE);
                    // The plate's facing does not matter.
                    CHECK(internal::ComputeWavePlateRetardance(Narrow(propagation),
                                                               Narrow(-normal),
                                                               Narrow(axis),
                                                               NarrowIndices(material.Ordinary, material.Extraordinary),
                                                               1) == static_cast<float32>(retardance));
                }
            }
        }
    }
    // At normal incidence an axis in the plate delays by (n_e - n_o) k d, and an axis along the normal not at all.
    constexpr float32 WAVENUMBER_THICKNESS = 100;
    const math::Vector2 quartz = NarrowIndices(QUARTZ_ORDINARY_INDEX, QUARTZ_EXTRAORDINARY_INDEX);
    const float64 inPlane = static_cast<float64>(
        internal::ComputeWavePlateRetardance({0, 0, 1}, {0, 0, 1}, {0.6F, 0.8F, 0}, quartz, WAVENUMBER_THICKNESS));
    CHECK(math::Abs(inPlane - (QUARTZ_EXTRAORDINARY_INDEX - QUARTZ_ORDINARY_INDEX) * 100) <= 1e-4);
    CHECK(math::Abs(static_cast<float64>(
              internal::ComputeWavePlateRetardance({0, 0, 1}, {0, 0, 1}, {0, 0, 1}, quartz, WAVENUMBER_THICKNESS))) <=
          1e-4);
}

TEST_CASE("A birefringent plate between polarizers matches the Jones polariscope",
          "[renderer][wave-polarization][birefringent-plate]")
{
    // Calcite keeps the retardances below about 40 radians, where binary32 still resolves the phase.
    const math::Vector2 calcite = NarrowIndices(CALCITE_ORDINARY_INDEX, CALCITE_EXTRAORDINARY_INDEX);
    const math::Vector3d normal{0, 0, 1};
    const math::Vector3d propagations[]{MakeUnit(0, 0, 1), MakeUnit(0.35, -0.25, 1), MakeUnit(-0.6, 0.2, 0.8)};
    constexpr float64 AXIS_AZIMUTHS_DEGREES[]{0, 22.5, 45, 67.5};
    constexpr float64 AXIS_TILTS_DEGREES[]{0, 40};
    constexpr float64 POLARIZER_DEGREES = 0;
    // Parallel, crossed and rotated analyzers.
    constexpr float64 ANALYZER_DEGREES[]{0, 90, 30};
    // A half-wave plate for calcite at normal incidence is pi / 0.172.
    constexpr float64 WAVENUMBER_THICKNESSES[]{0,
                                               5,
                                               math::kPi / (CALCITE_ORDINARY_INDEX - CALCITE_EXTRAORDINARY_INDEX),
                                               40,
                                               230};
    for (const math::Vector3d& propagation : propagations)
    {
        for (const float64 azimuth : AXIS_AZIMUTHS_DEGREES)
        {
            for (const float64 tilt : AXIS_TILTS_DEGREES)
            {
                for (const float64 analyzerDegrees : ANALYZER_DEGREES)
                {
                    for (const float64 wavenumberThickness : WAVENUMBER_THICKNESSES)
                    {
                        CAPTURE(propagation.X, propagation.Y, azimuth, tilt, analyzerDegrees, wavenumberThickness);
                        const math::Vector3d axis = MakeOpticAxis(azimuth, tilt);
                        const reference::NormalModes modes =
                            reference::ComputeReferenceNormalModes(propagation,
                                                                   normal,
                                                                   axis,
                                                                   CALCITE_ORDINARY_INDEX,
                                                                   CALCITE_EXTRAORDINARY_INDEX);
                        const float64 expected = reference::MeasureReferencePolariscope(
                            propagation,
                            MakePolarizerAxis(POLARIZER_DEGREES),
                            MakePolarizerAxis(analyzerDegrees),
                            axis,
                            wavenumberThickness * (modes.Extraordinary - modes.Ordinary));
                        const float64 measured = MeasurePolariscope(propagation,
                                                                    MakePolarizerAxis(POLARIZER_DEGREES),
                                                                    MakePolarizerAxis(analyzerDegrees),
                                                                    axis,
                                                                    calcite,
                                                                    wavenumberThickness);
                        CHECK(math::Abs(measured - expected) <= MEASUREMENT_TOLERANCE);
                    }
                }
            }
        }
    }
    // A half-wave plate at 45 degrees turns the polarizer's light onto the crossed analyzer.
    const float64 halfWave = math::kPi / (CALCITE_ORDINARY_INDEX - CALCITE_EXTRAORDINARY_INDEX);
    CHECK(math::Abs(MeasurePolariscope({0, 0, 1},
                                       MakePolarizerAxis(0),
                                       MakePolarizerAxis(90),
                                       MakeOpticAxis(45, 0),
                                       calcite,
                                       halfWave) -
                    0.5) <= MEASUREMENT_TOLERANCE);
    // Equal indices and the unpolarized sensor leave the measurement unchanged.
    const math::Vector2 isotropic = NarrowIndices(CALCITE_ORDINARY_INDEX, CALCITE_ORDINARY_INDEX);
    CHECK(math::Abs(MeasurePolariscope(propagations[1],
                                       MakePolarizerAxis(0),
                                       MakePolarizerAxis(90),
                                       MakeOpticAxis(45, 0),
                                       isotropic,
                                       halfWave) -
                    MeasurePolariscope(propagations[1],
                                       MakePolarizerAxis(0),
                                       MakePolarizerAxis(90),
                                       MakeOpticAxis(45, 0),
                                       isotropic,
                                       0)) <= MEASUREMENT_TOLERANCE);
    internal::WavePolarization sensor = internal::MakeWaveSensorPolarization({0, 0, 1}, {1, 0, 0}, false);
    internal::ApplyWaveBirefringentPlate(sensor, {0, 0, 1}, Narrow(MakeOpticAxis(45, 0)), calcite, 7);
    CHECK(math::Abs(static_cast<float64>(internal::MeasureWaveLinearPolarizer(sensor, {0.6F, 0.8F, 0})) - 0.5) <=
          MEASUREMENT_TOLERANCE);
}

TEST_CASE("A birefringent plate's measurement does not depend on the covector's frame",
          "[renderer][wave-polarization][birefringent-plate]")
{
    const math::Vector3 propagation = Narrow(MakeUnit(0.2, -0.3, 1));
    const math::Vector3 axis = Narrow(MakeOpticAxis(35, 20));
    const math::Vector3 polarizer = Narrow(MakePolarizerAxis(-15));
    const math::Vector2 calcite = NarrowIndices(CALCITE_ORDINARY_INDEX, CALCITE_EXTRAORDINARY_INDEX);
    constexpr float32 WAVENUMBER_THICKNESS = 11;
    const internal::WavePolarization analyzer =
        internal::MakeWaveSensorPolarization(propagation, Narrow(MakePolarizerAxis(70)), true);
    internal::WavePolarization original = analyzer;
    internal::ApplyWaveBirefringentPlate(original, {0, 0, 1}, axis, calcite, WAVENUMBER_THICKNESS);
    const float32 expected = internal::MeasureWaveLinearPolarizer(original, polarizer);
    CHECK(expected > 0.01F);
    constexpr int32 STEP_DEGREES = 41;
    constexpr int32 FULL_TURN_DEGREES = 360;
    for (int32 degrees = STEP_DEGREES; degrees < FULL_TURN_DEGREES; degrees += STEP_DEGREES)
    {
        CAPTURE(degrees);
        const float64 phi = degrees * RADIANS_PER_DEGREE;
        const math::Vector3 axisYWorld = math::Cross(analyzer.PropagationWorld, analyzer.AxisWorld);
        internal::WavePolarization turned = analyzer;
        turned.AxisWorld = analyzer.AxisWorld * static_cast<float32>(math::Cos(phi)) +
                           axisYWorld * static_cast<float32>(math::Sin(phi));
        turned.Covector = internal::RotateWaveStokesToAxis(
            analyzer.Covector,
            {static_cast<float32>(math::Cos(phi)), static_cast<float32>(math::Sin(phi))});
        internal::ApplyWaveBirefringentPlate(turned, {0, 0, 1}, axis, calcite, WAVENUMBER_THICKNESS);
        CHECK(math::Abs(static_cast<float64>(internal::MeasureWaveLinearPolarizer(turned, polarizer) - expected)) <=
              MEASUREMENT_TOLERANCE);
    }
}

TEST_CASE("Analytic spectral integration of a birefringent plate matches dense wavelength quadrature",
          "[renderer][wave-polarization][birefringent-plate]")
{
    // Steinberg 2019's control: unpolarized white light, a polarizer at 0 degrees, a quartz plate and an analyzer;
    // each detector function integrates the transmitted spectrum. The analytic integral expands the polariscope's
    // Jones intensity as Constant + Interference cos(2 pi Gamma / lambda) with the optical path difference Gamma; dense
    // quadrature integrates the Jones intensity itself at every wavelength. Neither models dispersion, as the paper.
    StaticArray<reference::SpectralBand, 6> bands{};
    const StaticArray<reference::SpectralBand, 3> cie = reference::MakeCieBands();
    bands[0] = cie[0];
    bands[1] = cie[1];
    bands[2] = cie[2];
    bands[3] = reference::MakeGaussianBand("narrow 450 nm", 450, 10);
    bands[4] = reference::MakeGaussianBand("broad 550 nm", 550, 40);
    bands[5] = reference::MakeGaussianBand("650 nm", 650, 25);
    struct Plate final
    {
        float64 ThicknessNanometers = 0;
        float64 ExtraordinaryIndex = QUARTZ_EXTRAORDINARY_INDEX;
    };
    // Equal indices, then quartz from 2 um to 1 mm.
    constexpr Plate PLATES[]{
        {50000, QUARTZ_ORDINARY_INDEX},
        {2000},
        {10000},
        {50000},
        {200000},
        {1000000},
    };
    constexpr float64 AXIS_AZIMUTHS_DEGREES[]{0, 22.5, 45, 67.5};
    constexpr float64 ANALYZER_DEGREES[]{0, 90, 30};
    const math::Vector3d normal{0, 0, 1};
    // Oblique light and a tilted axis, so Gamma also depends on the direction.
    const math::Vector3d propagation = MakeUnit(0.25, 0.1, 1);
    constexpr float64 AXIS_TILT_DEGREES = 15;
    StaticArray<float64, 6> largestErrors{};
    float64 analyticSeconds = 0;
    float64 denseSeconds = 0;
    usize evaluationCount = 0;
    for (const Plate& plate : PLATES)
    {
        for (const float64 azimuth : AXIS_AZIMUTHS_DEGREES)
        {
            const math::Vector3d axis = MakeOpticAxis(azimuth, AXIS_TILT_DEGREES);
            const reference::NormalModes modes = reference::ComputeReferenceNormalModes(propagation,
                                                                                        normal,
                                                                                        axis,
                                                                                        QUARTZ_ORDINARY_INDEX,
                                                                                        plate.ExtraordinaryIndex);
            const float64 opticalPathDifference = plate.ThicknessNanometers * (modes.Extraordinary - modes.Ordinary);
            for (const float64 analyzerDegrees : ANALYZER_DEGREES)
            {
                const reference::PolariscopeResponse response =
                    reference::MakeReferencePolariscope(propagation,
                                                        MakePolarizerAxis(0),
                                                        MakePolarizerAxis(analyzerDegrees),
                                                        axis);
                for (usize bandIndex = 0; bandIndex < bands.GetSize(); ++bandIndex)
                {
                    const reference::SpectralBand& band = bands[bandIndex];
                    CAPTURE(plate.ThicknessNanometers, azimuth, analyzerDegrees, band.Name, opticalPathDifference);
                    const time::Timestamp analyticStart = time::Now();
                    const float64 analytic =
                        response.Constant * reference::IntegrateReferenceBand(band) +
                        response.Interference * reference::IntegrateReferenceBandCosine(band, opticalPathDifference);
                    analyticSeconds += MeasureElapsedSeconds(analyticStart);
                    const time::Timestamp denseStart = time::Now();
                    const float64 dense = reference::IntegrateSimpson(
                        [&](float64 wavelength) {
                            return reference::EvaluateReferenceBand(band, wavelength) *
                                   reference::MeasureReferencePolariscope(propagation,
                                                                          MakePolarizerAxis(0),
                                                                          MakePolarizerAxis(analyzerDegrees),
                                                                          axis,
                                                                          math::kTau * opticalPathDifference /
                                                                              wavelength);
                        },
                        DENSE_FIRST_NANOMETERS,
                        DENSE_LAST_NANOMETERS,
                        DENSE_INTERVALS);
                    denseSeconds += MeasureElapsedSeconds(denseStart);
                    ++evaluationCount;
                    const float64 error = math::Abs(analytic - dense) / reference::IntegrateReferenceBand(band);
                    CHECK(error <= ANALYTIC_TOLERANCE);
                    largestErrors[bandIndex] = math::Max(largestErrors[bandIndex], error);
                }
            }
        }
    }
    for (usize bandIndex = 0; bandIndex < bands.GetSize(); ++bandIndex)
    {
        WARN(bands[bandIndex].Name << ": largest analytic - dense difference " << largestErrors[bandIndex]
                                   << " of the band's unpolarized integral");
    }
    const float64 count = static_cast<float64>(evaluationCount);
    WARN("cost per band integral: analytic " << analyticSeconds / count * 1e6 << " us, dense quadrature ("
                                             << DENSE_INTERVALS << " Simpson intervals) " << denseSeconds / count * 1e6
                                             << " us");
}
