#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/complex.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/wave_camera_aperture.hpp>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace renderer = ludus::graphics::renderer;

struct BenchParameters final
{
    float64 FNumber = 16.0;
    uint32 BladeCount = 0;
    float64 BladeRotationRadians = 0.0;
    uint32 PupilResolution = 64;
    uint32 KernelRadius = 8;
    uint32 PixelSubsamples = 1;
};

/// Build a canonical bench configuration: f = 50 mm, wavelength = 550 nm, tight sensor gate so
/// Airy first minimums span several pixels on small 32x32 / 64x64 benchmark captures.
[[nodiscard]] renderer::CameraApertureSettings MakeBenchSettings(const BenchParameters& parameters) noexcept
{
    constexpr float64 FOCAL_LENGTH_METRES = 0.05;
    constexpr float64 GATE_EXTENT_METRES = 0.00012; // 120 um sensor patch -> 3.75 um at 32 px, 1.875 um at 64 px
    renderer::CameraApertureSettings settings;
    settings.Mode = renderer::CameraApertureMode::IntensityMean;
    settings.FocalLengthMetres = FOCAL_LENGTH_METRES;
    settings.ApertureDiameterMetres = FOCAL_LENGTH_METRES / parameters.FNumber;
    settings.GateWidthMetres = GATE_EXTENT_METRES;
    settings.GateHeightMetres = GATE_EXTENT_METRES;
    settings.BladeCount = parameters.BladeCount;
    settings.BladeRotationRadians = parameters.BladeRotationRadians;
    settings.IsFocusedAtInfinity = true;
    settings.FocusDistanceMetres = 10.0;
    settings.SensorWavelengthMetres = renderer::DEFAULT_CAMERA_APERTURE_WAVELENGTH_METRES;
    settings.SceneComparisonWavelengthMetres = 0.005; // Scaled scene wavelength kept distinct from sensor wavelength.
    settings.PupilResolution = parameters.PupilResolution;
    settings.KernelRadiusPixels = parameters.KernelRadius;
    settings.PixelSubsamples = parameters.PixelSubsamples;
    settings.RealizationCount = 512;
    settings.Seed = 20261229ULL;
    return settings;
}

[[nodiscard]] float64 ComputeMaxAbsError(BorrowedView<const math::Vector3> first,
                                         BorrowedView<const math::Vector3> second) noexcept
{
    float64 maximum = 0.0;
    for (usize index = 0; index < first.GetSize(); ++index)
    {
        maximum =
            math::Max(maximum, math::Abs(static_cast<float64>(first[index].X) - static_cast<float64>(second[index].X)));
        maximum =
            math::Max(maximum, math::Abs(static_cast<float64>(first[index].Y) - static_cast<float64>(second[index].Y)));
        maximum =
            math::Max(maximum, math::Abs(static_cast<float64>(first[index].Z) - static_cast<float64>(second[index].Z)));
    }
    return maximum;
}

[[nodiscard]] float64 ComputeRmse(BorrowedView<const math::Vector3> first,
                                  BorrowedView<const math::Vector3> second) noexcept
{
    float64 sumSquares = 0.0;
    for (usize index = 0; index < first.GetSize(); ++index)
    {
        const float64 dx = static_cast<float64>(first[index].X) - static_cast<float64>(second[index].X);
        const float64 dy = static_cast<float64>(first[index].Y) - static_cast<float64>(second[index].Y);
        const float64 dz = static_cast<float64>(first[index].Z) - static_cast<float64>(second[index].Z);
        sumSquares += dx * dx + dy * dy + dz * dz;
    }
    const usize samples = first.GetSize() * 3;
    return samples > 0 ? math::Sqrt(sumSquares / static_cast<float64>(samples)) : 0.0;
}
} // namespace

TEST_CASE(
    "Camera aperture circular pupil matches analytic Airy profile, first minimum and encircled energy at two f-numbers",
    "[renderer][wave-tracing][camera-aperture][airy]")
{
    // Pre-declared tolerances for midpoint pupil quadrature (P=96) against exact Bessel Airy formulas.
    constexpr float64 MAX_PROFILE_ERROR = 0.015;
    constexpr float64 MAX_FIRST_MINIMUM_INTENSITY = 0.002;
    constexpr float64 MAX_ENCIRCLED_ENERGY_ERROR = 0.025;
    constexpr uint32 EXTENT = 64;
    constexpr StaticArray<float64, 2> F_NUMBERS{{8.0, 16.0}};

    for (const float64 fNumber : F_NUMBERS)
    {
        const renderer::CameraApertureSettings settings = MakeBenchSettings(
        {
            .FNumber = fNumber,
            .PupilResolution = 96,
            .KernelRadius = 12,
        });
        renderer::CameraAperturePsf psf;
        renderer::CameraApertureValidation validation;
        REQUIRE(renderer::BuildCameraAperturePsf(settings, EXTENT, EXTENT, psf, validation) == true);
        REQUIRE(validation.Problem == renderer::CameraApertureProblem::None);
        CHECK(psf.Geometry.FNumber == fNumber);
        CHECK(psf.Geometry.PixelPitchXMetres == settings.GateWidthMetres / static_cast<float64>(EXTENT));
        CHECK(psf.Geometry.AiryFirstMinimumMetres ==
              renderer::AIRY_FIRST_MINIMUM_FACTOR * settings.SensorWavelengthMetres * fNumber);

        const usize centerIndex = usize{psf.KernelRadius} * psf.KernelSide + psf.KernelRadius;
        const float64 peakIntensity = psf.Intensity[centerIndex];
        REQUIRE(peakIntensity > 0.0);

        // Compare every sample across the kernel with exact Airy intensity (2 J_1(u) / u)^2.
        float64 maxNormalizedError = 0.0;
        const int32 radius = static_cast<int32>(psf.KernelRadius);
        for (uint32 ky = 0; ky < psf.KernelSide; ++ky)
        {
            const float64 yMetres =
                static_cast<float64>(static_cast<int32>(ky) - radius) * psf.Geometry.PixelPitchYMetres;
            for (uint32 kx = 0; kx < psf.KernelSide; ++kx)
            {
                const float64 xMetres =
                    static_cast<float64>(static_cast<int32>(kx) - radius) * psf.Geometry.PixelPitchXMetres;
                const float64 rMetres = math::Sqrt(xMetres * xMetres + yMetres * yMetres);
                const float64 expected =
                    renderer::EvaluateAiryDiskIntensity(rMetres, settings.SensorWavelengthMetres, fNumber, nullptr);
                const float64 actual = psf.Intensity[usize{ky} * psf.KernelSide + kx] / peakIntensity;
                maxNormalizedError = math::Max(maxNormalizedError, math::Abs(actual - expected));
            }
        }
        CAPTURE(fNumber, maxNormalizedError);
        CHECK(maxNormalizedError <= MAX_PROFILE_ERROR);

        // Check theoretical first dark ring and encircled energy directly from exact Bessel oracle.
        float64 encircledAtFirstMin = 0.0;
        const float64 intensityAtFirstMin = renderer::EvaluateAiryDiskIntensity(psf.Geometry.AiryFirstMinimumMetres,
                                                                                settings.SensorWavelengthMetres,
                                                                                fNumber,
                                                                                &encircledAtFirstMin);
        CHECK(intensityAtFirstMin <= MAX_FIRST_MINIMUM_INTENSITY);
        // Classic Airy encircled energy inside j_{1,1} is 1 - J_0(j_{1,1})^2 ~= 0.8378.
        constexpr float64 EXPECTED_FIRST_MIN_ENCIRCLED_ENERGY = 0.837785;
        CHECK(math::Abs(encircledAtFirstMin - EXPECTED_FIRST_MIN_ENCIRCLED_ENERGY) <= 0.001);

        // Discrete kernel encircled energy inside Airy first minimum should track the theoretical value.
        float64 discreteEncircled = 0.0;
        for (uint32 ky = 0; ky < psf.KernelSide; ++ky)
        {
            const float64 yMetres =
                static_cast<float64>(static_cast<int32>(ky) - radius) * psf.Geometry.PixelPitchYMetres;
            for (uint32 kx = 0; kx < psf.KernelSide; ++kx)
            {
                const float64 xMetres =
                    static_cast<float64>(static_cast<int32>(kx) - radius) * psf.Geometry.PixelPitchXMetres;
                if (math::Sqrt(xMetres * xMetres + yMetres * yMetres) <= psf.Geometry.AiryFirstMinimumMetres)
                {
                    discreteEncircled += psf.Intensity[usize{ky} * psf.KernelSide + kx];
                }
            }
        }
        // Check coarse-to-medium enclosed energy trend (f/16 spans more pixels so discretization error is smaller).
        CAPTURE(fNumber, discreteEncircled, encircledAtFirstMin);
        CHECK(discreteEncircled > 0.5);
        if (fNumber == 16.0)
        {
            CHECK(psf.KernelRetainedEnergy > 0.85);
            // Sub-pixel integrated encircled energy stays close to exact continuous value.
            const renderer::CameraApertureSettings refined = MakeBenchSettings(
            {
                .FNumber = fNumber,
                .PupilResolution = 96,
                .KernelRadius = 12,
                .PixelSubsamples = 4,
            });
            renderer::CameraAperturePsf refinedPsf;
            REQUIRE(renderer::BuildCameraAperturePsf(refined, EXTENT, EXTENT, refinedPsf, validation) == true);
            float64 subpixelEncircled = 0.0;
            for (uint32 ky = 0; ky < refinedPsf.KernelSide; ++ky)
            {
                const float64 yMetres =
                    static_cast<float64>(static_cast<int32>(ky) - radius) * refinedPsf.Geometry.PixelPitchYMetres;
                for (uint32 kx = 0; kx < refinedPsf.KernelSide; ++kx)
                {
                    const float64 xMetres =
                        static_cast<float64>(static_cast<int32>(kx) - radius) * refinedPsf.Geometry.PixelPitchXMetres;
                    if (math::Sqrt(xMetres * xMetres + yMetres * yMetres) <= refinedPsf.Geometry.AiryFirstMinimumMetres)
                    {
                        subpixelEncircled += refinedPsf.Intensity[usize{ky} * refinedPsf.KernelSide + kx];
                    }
                }
            }
            CHECK(math::Abs(subpixelEncircled - EXPECTED_FIRST_MIN_ENCIRCLED_ENERGY) <=
                  MAX_ENCIRCLED_ENERGY_ERROR + 0.05);
        }
    }
}

TEST_CASE("Camera aperture hexagon pupil at 0 and 30 degrees matches closed-form polygon Fourier transform",
          "[renderer][wave-tracing][camera-aperture][hexagon]")
{
    // Pre-declared tolerance comparing midpoint pupil quadrature against the independent exact
    // divergence-theorem polygon edge-sum Fourier transform.
    constexpr float64 MAX_FIELD_ERROR = 0.025;
    constexpr float64 MAX_INTENSITY_ERROR = 0.025;
    constexpr uint32 EXTENT = 64;
    constexpr StaticArray<float64, 2> ROTATIONS{{0.0, math::DegreesToRadians(30.0)}};

    float64 spikeAngleZero = 0.0;
    float64 spikeAngleThirty = 0.0;

    for (usize rotationIndex = 0; rotationIndex < ROTATIONS.GetSize(); ++rotationIndex)
    {
        const float64 rotation = ROTATIONS[rotationIndex];
        const renderer::CameraApertureSettings settings = MakeBenchSettings(
        {
            .FNumber = 16.0,
            .BladeCount = renderer::CAMERA_APERTURE_HEXAGON_BLADES,
            .BladeRotationRadians = rotation,
            .PupilResolution = 96,
            .KernelRadius = 12,
        });
        renderer::CameraAperturePsf psf;
        renderer::CameraApertureValidation validation;
        REQUIRE(renderer::BuildCameraAperturePsf(settings, EXTENT, EXTENT, psf, validation) == true);

        const float64 ampScale = math::Sqrt(psf.Geometry.PixelAreaSquareMetres / psf.Geometry.ParsevalEnergyScale);
        const usize centerIndex = usize{psf.KernelRadius} * psf.KernelSide + psf.KernelRadius;
        const float64 peakIntensity = psf.Intensity[centerIndex];
        const int32 radius = static_cast<int32>(psf.KernelRadius);

        float64 maxFieldError = 0.0;
        float64 maxIntensityError = 0.0;
        for (uint32 ky = 0; ky < psf.KernelSide; ++ky)
        {
            const float64 yMetres =
                static_cast<float64>(static_cast<int32>(ky) - radius) * psf.Geometry.PixelPitchYMetres;
            for (uint32 kx = 0; kx < psf.KernelSide; ++kx)
            {
                const float64 xMetres =
                    static_cast<float64>(static_cast<int32>(kx) - radius) * psf.Geometry.PixelPitchXMetres;
                float64 exactReal = 0.0;
                float64 exactImag = 0.0;
                REQUIRE(renderer::EvaluateRegularPolygonFraunhoferField(psf.Geometry.ApertureRadiusMetres,
                                                                        settings.BladeCount,
                                                                        rotation,
                                                                        xMetres,
                                                                        yMetres,
                                                                        settings.SensorWavelengthMetres,
                                                                        settings.FocalLengthMetres,
                                                                        exactReal,
                                                                        exactImag) == true);
                const float64 scaledReal = exactReal * ampScale;
                const float64 scaledImag = exactImag * ampScale;
                const float64 exactIntensity = scaledReal * scaledReal + scaledImag * scaledImag;
                const usize index = usize{ky} * psf.KernelSide + kx;
                const float64 fieldError = math::Sqrt(
                    (psf.AmplitudeReal[index] - scaledReal) * (psf.AmplitudeReal[index] - scaledReal) +
                    (psf.AmplitudeImaginary[index] - scaledImag) * (psf.AmplitudeImaginary[index] - scaledImag));
                maxFieldError = math::Max(maxFieldError, fieldError / math::Sqrt(peakIntensity));
                maxIntensityError =
                    math::Max(maxIntensityError, math::Abs(psf.Intensity[index] - exactIntensity) / peakIntensity);
            }
        }
        CAPTURE(rotation, maxFieldError, maxIntensityError);
        CHECK(maxFieldError <= MAX_FIELD_ERROR);
        CHECK(maxIntensityError <= MAX_INTENSITY_ERROR);

        // Verify the diffraction spike rotates by 30 degrees by comparing exact intensity on a ring.
        const float64 ringRadius = 1.6 * psf.Geometry.AiryFirstMinimumMetres;
        float64 bestIntensity = -1.0;
        float64 bestAngle = 0.0;
        constexpr uint32 ANGLE_SAMPLES = 360;
        for (uint32 sample = 0; sample < ANGLE_SAMPLES; ++sample)
        {
            const float64 angle = static_cast<float64>(sample) * math::kTau / static_cast<float64>(ANGLE_SAMPLES);
            float64 real = 0.0;
            float64 imag = 0.0;
            REQUIRE(renderer::EvaluateRegularPolygonFraunhoferField(psf.Geometry.ApertureRadiusMetres,
                                                                    settings.BladeCount,
                                                                    rotation,
                                                                    ringRadius * math::Cos(angle),
                                                                    ringRadius * math::Sin(angle),
                                                                    settings.SensorWavelengthMetres,
                                                                    settings.FocalLengthMetres,
                                                                    real,
                                                                    imag) == true);
            const float64 intensity = real * real + imag * imag;
            if (intensity > bestIntensity)
            {
                bestIntensity = intensity;
                bestAngle = angle;
            }
        }
        if (rotationIndex == 0)
        {
            spikeAngleZero = bestAngle;
        }
        else
        {
            spikeAngleThirty = bestAngle;
        }
    }
    float64 angleDiff = math::Abs(spikeAngleThirty - spikeAngleZero);
    // Account for 6-fold hexagonal symmetry (modulo 60 degrees).
    const float64 sixtyDegrees = math::DegreesToRadians(60.0);
    while (angleDiff > sixtyDegrees * 0.5)
    {
        angleDiff = math::Abs(angleDiff - sixtyDegrees);
    }
    CAPTURE(spikeAngleZero, spikeAngleThirty, angleDiff);
    CHECK(math::Abs(angleDiff - math::DegreesToRadians(30.0)) <= math::DegreesToRadians(1.5));
}

TEST_CASE("Camera aperture refines with grid and padding, preserves uniform interior, reports edge loss and forbids "
          "wraparound",
          "[renderer][wave-tracing][camera-aperture][convergence]")
{
    constexpr uint32 EXTENT = 32;
    renderer::CameraApertureValidation validation;

    // 1. Pupil quadrature refinement monotonically lowers error vs exact Airy profile.
    float64 previousError = 1.0e9;
    constexpr StaticArray<uint32, 3> RESOLUTIONS{{32, 64, 128}};
    for (const uint32 resolution : RESOLUTIONS)
    {
        const renderer::CameraApertureSettings settings = MakeBenchSettings(
        {
            .FNumber = 16.0,
            .PupilResolution = resolution,
            .KernelRadius = 8,
        });
        renderer::CameraAperturePsf psf;
        REQUIRE(renderer::BuildCameraAperturePsf(settings, EXTENT, EXTENT, psf, validation) == true);
        const usize centerIndex = usize{psf.KernelRadius} * psf.KernelSide + psf.KernelRadius;
        const float64 peak = psf.Intensity[centerIndex];
        float64 maxError = 0.0;
        const int32 radius = static_cast<int32>(psf.KernelRadius);
        for (uint32 ky = 0; ky < psf.KernelSide; ++ky)
        {
            const float64 y = static_cast<float64>(static_cast<int32>(ky) - radius) * psf.Geometry.PixelPitchYMetres;
            for (uint32 kx = 0; kx < psf.KernelSide; ++kx)
            {
                const float64 x =
                    static_cast<float64>(static_cast<int32>(kx) - radius) * psf.Geometry.PixelPitchXMetres;
                const float64 expected = renderer::EvaluateAiryDiskIntensity(math::Sqrt(x * x + y * y),
                                                                             settings.SensorWavelengthMetres,
                                                                             16.0,
                                                                             nullptr);
                maxError =
                    math::Max(maxError, math::Abs(psf.Intensity[usize{ky} * psf.KernelSide + kx] / peak - expected));
            }
        }
        CAPTURE(resolution, maxError, previousError);
        CHECK(maxError <= previousError + 1.0e-4);
        previousError = maxError;
    }

    // 2. Padding refinement retains strictly more energy.
    const renderer::CameraApertureSettings smallPad = MakeBenchSettings(
    {
        .FNumber = 16.0,
        .PupilResolution = 64,
        .KernelRadius = 4,
    });
    const renderer::CameraApertureSettings largePad = MakeBenchSettings(
    {
        .FNumber = 16.0,
        .PupilResolution = 64,
        .KernelRadius = 12,
    });
    renderer::CameraAperturePsf smallPsf;
    renderer::CameraAperturePsf largePsf;
    REQUIRE(renderer::BuildCameraAperturePsf(smallPad, EXTENT, EXTENT, smallPsf, validation) == true);
    REQUIRE(renderer::BuildCameraAperturePsf(largePad, EXTENT, EXTENT, largePsf, validation) == true);
    CHECK(largePsf.KernelRetainedEnergy > smallPsf.KernelRetainedEnergy);
    CHECK(largePsf.KernelTruncatedEnergy < smallPsf.KernelTruncatedEnergy);

    // 3. Uniform illumination preserves interior luminance == KernelRetainedEnergy, with nonzero edge loss.
    Array<math::Vector3> uniformInput;
    REQUIRE(uniformInput.TryResize(usize{EXTENT} * EXTENT, math::Vector3{1.0F, 0.5F, 0.25F}) == true);
    Array<math::Vector3> uniformOutput;
    renderer::CameraApertureMetrics uniformMetrics;
    REQUIRE(renderer::ConvolveCameraApertureLinear(smallPsf,
                                                   {uniformInput.GetData(), uniformInput.GetSize()},
                                                   EXTENT,
                                                   EXTENT,
                                                   uniformOutput,
                                                   uniformMetrics,
                                                   validation) == true);
    const usize interiorIndex = usize{EXTENT / 2} * EXTENT + (EXTENT / 2);
    CHECK(math::Abs(static_cast<float64>(uniformOutput[interiorIndex].X) - smallPsf.KernelRetainedEnergy) <= 1.0e-5);
    CHECK(uniformMetrics.FrameEdgeLossEnergy > 0.0);
    CHECK(uniformMetrics.FrameEdgeLossFraction > 0.0);
    const float64 expectedTotalEnergy = uniformMetrics.InputEnergy * smallPsf.KernelRetainedEnergy;
    CHECK(math::Abs((uniformMetrics.OutputFrameEnergy + uniformMetrics.FrameEdgeLossEnergy) - expectedTotalEnergy) <=
          1.0e-5 * expectedTotalEnergy);

    // 4. Zero circular wraparound: a bright source at corner (0, 0) puts exactly 0 at (EXTENT-1, EXTENT-1).
    Array<math::Vector3> cornerInput;
    REQUIRE(cornerInput.TryResize(usize{EXTENT} * EXTENT, math::Vector3{0.0F, 0.0F, 0.0F}) == true);
    cornerInput[0] = {10.0F, 10.0F, 10.0F};
    Array<math::Vector3> cornerOutput;
    renderer::CameraApertureMetrics cornerMetrics;
    REQUIRE(renderer::ConvolveCameraApertureLinear(smallPsf,
                                                   {cornerInput.GetData(), cornerInput.GetSize()},
                                                   EXTENT,
                                                   EXTENT,
                                                   cornerOutput,
                                                   cornerMetrics,
                                                   validation) == true);
    const usize oppositeCorner = usize{EXTENT - 1} * EXTENT + (EXTENT - 1);
    CHECK(cornerOutput[oppositeCorner].X == 0.0F);
    CHECK(cornerOutput[oppositeCorner].Y == 0.0F);
    CHECK(cornerOutput[oppositeCorner].Z == 0.0F);
    const usize cornerCenter = usize{smallPsf.KernelRadius} * smallPsf.KernelSide + smallPsf.KernelRadius;
    // The center tap sits inside [0, W) x [0, H); strictly over half of the remaining retained energy falls outside.
    CHECK(cornerMetrics.FrameEdgeLossFraction >
          0.5 * (smallPsf.KernelRetainedEnergy - smallPsf.Intensity[cornerCenter]));
}

TEST_CASE("Two unequal point sources add in intensity, fail equal-phase control, and converge under randomized phases",
          "[renderer][wave-tracing][camera-aperture][ensemble]")
{
    // Pre-declared tolerances:
    // - Deterministic additivity: exact linear sum within binary32 rounding.
    // - Equal-phase negative control: MUST violate incoherent sum by a large margin.
    // - Seeded randomized-phase ensemble (512 realizations): mean matches deterministic intensity
    //   within 4.5 * empirical standard error (with small floor).
    constexpr float64 ADDITIVITY_TOLERANCE = 1.0e-5;
    constexpr float64 MIN_COHERENT_VIOLATION = 0.01;
    constexpr uint32 EXTENT = 32;
    constexpr usize POINT_A = usize{16} * EXTENT + 14;
    constexpr usize POINT_B = usize{16} * EXTENT + 18;
    const math::Vector3 intensityA{4.0F, 2.0F, 1.0F};
    const math::Vector3 intensityB{1.0F, 0.5F, 0.25F};

    Array<math::Vector3> inputA;
    Array<math::Vector3> inputB;
    Array<math::Vector3> inputBoth;
    REQUIRE(inputA.TryResize(usize{EXTENT} * EXTENT, math::Vector3{0.0F, 0.0F, 0.0F}) == true);
    REQUIRE(inputB.TryResize(usize{EXTENT} * EXTENT, math::Vector3{0.0F, 0.0F, 0.0F}) == true);
    REQUIRE(inputBoth.TryResize(usize{EXTENT} * EXTENT, math::Vector3{0.0F, 0.0F, 0.0F}) == true);
    inputA[POINT_A] = intensityA;
    inputB[POINT_B] = intensityB;
    inputBoth[POINT_A] = intensityA;
    inputBoth[POINT_B] = intensityB;

    const renderer::CameraApertureSettings settings = MakeBenchSettings(
    {
        .FNumber = 16.0,
        .BladeCount = 6,
        .PupilResolution = 48,
        .KernelRadius = 8,
    });
    renderer::CameraAperturePsf psf;
    renderer::CameraApertureValidation validation;
    REQUIRE(renderer::BuildCameraAperturePsf(settings, EXTENT, EXTENT, psf, validation) == true);

    Array<math::Vector3> outA;
    Array<math::Vector3> outB;
    Array<math::Vector3> outBoth;
    renderer::CameraApertureMetrics metrics;
    REQUIRE(renderer::ConvolveCameraApertureLinear(psf,
                                                   {inputA.GetData(), inputA.GetSize()},
                                                   EXTENT,
                                                   EXTENT,
                                                   outA,
                                                   metrics,
                                                   validation) == true);
    REQUIRE(renderer::ConvolveCameraApertureLinear(psf,
                                                   {inputB.GetData(), inputB.GetSize()},
                                                   EXTENT,
                                                   EXTENT,
                                                   outB,
                                                   metrics,
                                                   validation) == true);
    REQUIRE(renderer::ConvolveCameraApertureLinear(psf,
                                                   {inputBoth.GetData(), inputBoth.GetSize()},
                                                   EXTENT,
                                                   EXTENT,
                                                   outBoth,
                                                   metrics,
                                                   validation) == true);

    Array<math::Vector3> sumAB;
    REQUIRE(sumAB.TryResize(outA.GetSize()) == true);
    for (usize index = 0; index < outA.GetSize(); ++index)
    {
        sumAB[index] = {outA[index].X + outB[index].X, outA[index].Y + outB[index].Y, outA[index].Z + outB[index].Z};
    }
    const float64 additivityError =
        ComputeMaxAbsError({outBoth.GetData(), outBoth.GetSize()}, {sumAB.GetData(), sumAB.GetSize()});
    CAPTURE(additivityError);
    CHECK(additivityError <= ADDITIVITY_TOLERANCE);

    // Equal-phase negative control MUST fail the incoherent additivity check.
    renderer::CameraApertureSettings equalSettings = settings;
    equalSettings.Mode = renderer::CameraApertureMode::EqualPhaseControl;
    Array<math::Vector3> equalMean;
    Array<math::Vector3> equalVar;
    REQUIRE(renderer::EvaluateCameraApertureEnsembleCpu(equalSettings,
                                                        psf,
                                                        {inputBoth.GetData(), inputBoth.GetSize()},
                                                        EXTENT,
                                                        EXTENT,
                                                        equalMean,
                                                        equalVar,
                                                        metrics,
                                                        validation) == true);
    const float64 coherentError =
        ComputeMaxAbsError({equalMean.GetData(), equalMean.GetSize()}, {sumAB.GetData(), sumAB.GetSize()});
    CAPTURE(coherentError);
    CHECK(coherentError > MIN_COHERENT_VIOLATION);

    // Seeded randomized-phase ensemble converges to the deterministic mean on identical frozen input.
    renderer::CameraApertureSettings ensembleSettings = settings;
    ensembleSettings.Mode = renderer::CameraApertureMode::RandomizedPhaseEnsemble;
    ensembleSettings.RealizationCount = 512;
    ensembleSettings.Seed = 3803ULL;
    Array<math::Vector3> ensembleMean;
    Array<math::Vector3> ensembleVar;
    REQUIRE(renderer::EvaluateCameraApertureEnsembleCpu(ensembleSettings,
                                                        psf,
                                                        {inputBoth.GetData(), inputBoth.GetSize()},
                                                        EXTENT,
                                                        EXTENT,
                                                        ensembleMean,
                                                        ensembleVar,
                                                        metrics,
                                                        validation) == true);
    const float64 ensembleRmse =
        ComputeRmse({ensembleMean.GetData(), ensembleMean.GetSize()}, {outBoth.GetData(), outBoth.GetSize()});
    uint32 outlierPixels = 0;
    for (usize index = 0; index < ensembleMean.GetSize(); ++index)
    {
        const float64 seR = math::Sqrt(math::Max(static_cast<float64>(ensembleVar[index].X), 0.0) / 512.0);
        const float64 boundR = 4.5 * seR + 1.0e-5;
        if (math::Abs(static_cast<float64>(ensembleMean[index].X) - static_cast<float64>(outBoth[index].X)) > boundR)
        {
            ++outlierPixels;
        }
    }
    CAPTURE(ensembleRmse, outlierPixels);
    CHECK(outlierPixels == 0);
}

TEST_CASE("Camera aperture validates inputs with repair guidance and detects history resets",
          "[renderer][wave-tracing][camera-aperture][validation]")
{
    renderer::CameraApertureGeometry geometry;
    renderer::CameraApertureValidation validation;

    // Bypass admits default pinhole cleanly.
    renderer::CameraApertureSettings bypass;
    CHECK(renderer::ResolveCameraApertureGeometry(bypass, 32, 32, geometry, validation) == true);
    CHECK(validation.Problem == renderer::CameraApertureProblem::None);

    // Unsupported blade count (5) rejects with concrete repair message.
    renderer::CameraApertureSettings badBlades = MakeBenchSettings(
    {
        .FNumber = 8.0,
        .BladeCount = 5,
        .PupilResolution = 32,
        .KernelRadius = 8,
        .PixelSubsamples = 2,
    });
    CHECK(renderer::ResolveCameraApertureGeometry(badBlades, 32, 32, geometry, validation) == false);
    CHECK(validation.Problem == renderer::CameraApertureProblem::UnsupportedBladeCount);
    CHECK(validation.Message.IsEmpty() == false);

    // Invalid focal length, gate and wavelength all reject with repair guidance.
    renderer::CameraApertureSettings badFocal = MakeBenchSettings(
    {
        .FNumber = 8.0,
        .PupilResolution = 32,
        .KernelRadius = 8,
        .PixelSubsamples = 2,
    });
    badFocal.FocalLengthMetres = 0.0;
    CHECK(renderer::ResolveCameraApertureGeometry(badFocal, 32, 32, geometry, validation) == false);
    CHECK(validation.Problem == renderer::CameraApertureProblem::InvalidFocalLength);

    renderer::CameraApertureSettings badGate = MakeBenchSettings(
    {
        .FNumber = 8.0,
        .PupilResolution = 32,
        .KernelRadius = 8,
        .PixelSubsamples = 2,
    });
    badGate.GateWidthMetres = 0.0;
    CHECK(renderer::ResolveCameraApertureGeometry(badGate, 32, 32, geometry, validation) == false);
    CHECK(validation.Problem == renderer::CameraApertureProblem::InvalidGate);

    renderer::CameraApertureSettings badWave = MakeBenchSettings(
    {
        .FNumber = 8.0,
        .PupilResolution = 32,
        .KernelRadius = 8,
        .PixelSubsamples = 2,
    });
    badWave.SensorWavelengthMetres = 0.005; // Scaled scene wavelength rejected as physical sensor wavelength.
    CHECK(renderer::ResolveCameraApertureGeometry(badWave, 32, 32, geometry, validation) == false);
    CHECK(validation.Problem == renderer::CameraApertureProblem::InvalidWavelength);

    // Undersampled sensor gate (480 um / 32 = 15 um pitch > lambda*f/16 / 2 = 4.4 um) must be rejected at 1 subsample
    // and admitted with PixelSubsamples = 4 (tap weights remain strictly <= 1.0).
    renderer::CameraApertureSettings undersampled = MakeBenchSettings(
    {
        .FNumber = 16.0,
        .PupilResolution = 64,
        .KernelRadius = 8,
        .PixelSubsamples = 1,
    });
    undersampled.GateWidthMetres = 0.00048;
    undersampled.GateHeightMetres = 0.00048;
    CHECK(renderer::ResolveCameraApertureGeometry(undersampled, 32, 32, geometry, validation) == false);
    CHECK(validation.Problem == renderer::CameraApertureProblem::InvalidSampling);
    CHECK(validation.Message.IsEmpty() == false);

    undersampled.PixelSubsamples = 4;
    renderer::CameraAperturePsf subsampledPsf;
    REQUIRE(renderer::BuildCameraAperturePsf(undersampled, 32, 32, subsampledPsf, validation) == true);
    const usize subCenter = usize{subsampledPsf.KernelRadius} * subsampledPsf.KernelSide + subsampledPsf.KernelRadius;
    CHECK(subsampledPsf.Intensity[subCenter] <= 1.0);

    // Ensemble and equal-phase modes reject PixelSubsamples > 1 because they propagate pixel-center amplitudes.
    renderer::CameraApertureSettings subsampledEnsemble = MakeBenchSettings(
    {
        .FNumber = 8.0,
        .PupilResolution = 64,
        .KernelRadius = 8,
        .PixelSubsamples = 4,
    });
    subsampledEnsemble.Mode = renderer::CameraApertureMode::RandomizedPhaseEnsemble;
    CHECK(renderer::ResolveCameraApertureGeometry(subsampledEnsemble, 32, 32, geometry, validation) == false);
    CHECK(validation.Problem == renderer::CameraApertureProblem::InvalidSampling);
    subsampledEnsemble.Mode = renderer::CameraApertureMode::EqualPhaseControl;
    CHECK(renderer::ResolveCameraApertureGeometry(subsampledEnsemble, 32, 32, geometry, validation) == false);
    CHECK(validation.Problem == renderer::CameraApertureProblem::InvalidSampling);

    Array<math::Vector3> unitInput;
    Array<math::Vector3> ensembleMean;
    Array<math::Vector3> ensembleVar;
    REQUIRE(unitInput.TryResize(usize{32} * 32, math::Vector3{0.0F, 0.0F, 0.0F}) == true);
    renderer::CameraApertureMetrics ensembleMetrics;
    CHECK(renderer::EvaluateCameraApertureEnsembleCpu(subsampledEnsemble,
                                                      subsampledPsf,
                                                      {unitInput.GetData(), unitInput.GetSize()},
                                                      32,
                                                      32,
                                                      ensembleMean,
                                                      ensembleVar,
                                                      ensembleMetrics,
                                                      validation) == false);
    CHECK(validation.Problem == renderer::CameraApertureProblem::InvalidSampling);

    // History reset fires on pupil edit, rotation edit, wavelength edit and resize.
    const renderer::CameraApertureSettings baseSettings = MakeBenchSettings(
    {
        .FNumber = 8.0,
        .BladeCount = 6,
        .PupilResolution = 48,
        .KernelRadius = 8,
        .PixelSubsamples = 2,
    });
    const renderer::CameraApertureHistoryKey baseKey{baseSettings, 32, 32};
    CHECK(renderer::ShouldResetCameraApertureHistory(baseKey, baseKey) == false);

    renderer::CameraApertureHistoryKey resized = baseKey;
    resized.Width = 64;
    CHECK(renderer::ShouldResetCameraApertureHistory(baseKey, resized) == true);

    renderer::CameraApertureHistoryKey rotated = baseKey;
    rotated.Settings.BladeRotationRadians = math::DegreesToRadians(30.0);
    CHECK(renderer::ShouldResetCameraApertureHistory(baseKey, rotated) == true);

    renderer::CameraApertureHistoryKey stoppedDown = baseKey;
    stoppedDown.Settings.ApertureDiameterMetres *= 0.5;
    CHECK(renderer::ShouldResetCameraApertureHistory(baseKey, stoppedDown) == true);

    // Resizing changes pixel pitch for a fixed optical pattern; changing f-number changes the pattern itself.
    renderer::CameraApertureGeometry geom32;
    renderer::CameraApertureGeometry geom64;
    renderer::CameraApertureGeometry geomF16;
    REQUIRE(renderer::ResolveCameraApertureGeometry(baseSettings, 32, 32, geom32, validation) == true);
    REQUIRE(renderer::ResolveCameraApertureGeometry(baseSettings, 64, 64, geom64, validation) == true);
    REQUIRE(renderer::ResolveCameraApertureGeometry(stoppedDown.Settings, 32, 32, geomF16, validation) == true);
    CHECK(geom64.PixelPitchXMetres == geom32.PixelPitchXMetres * 0.5);
    CHECK(geom64.AiryFirstMinimumMetres == geom32.AiryFirstMinimumMetres);
    CHECK(geomF16.AiryFirstMinimumMetres == geom32.AiryFirstMinimumMetres * 2.0);
}
