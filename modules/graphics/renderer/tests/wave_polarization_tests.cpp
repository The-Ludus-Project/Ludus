// Polarimetric wave tracing helpers (src/wave_polarization.cpp) against analytic polarizer and Fresnel references
// evaluated independently in binary64. polarimetric-wave-tracing.md, "Polarimetric wave tracing", declares the
// representation: a camera path carries the adjoint Stokes covector of its measurement. The Rayleigh phase matrix of
// volume events is checked against the analytic degree of polarization of single scattering and against the induced
// dipole of wave_rayleigh_reference.h.
#include "../src/internal/reference_conductor.h"
#include "../src/internal/reference_polarization.h"
#include "../src/internal/wave_polarization.h"
#include "fresnel_reference.h"
#include "wave_polarization_sweep.h"
#include "wave_rayleigh_reference.h"
#include <catch2/catch_test_macros.hpp>
#include <ludus/content/scene_format/conductor_spectrum.h>
#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace internal = ludus::graphics::renderer::internal;
namespace format = ludus::content::scene_format;
namespace sweep = ludus::renderer_tests::wave_polarization_sweep;
using ludus::renderer_tests::Complex64;
using ludus::renderer_tests::ComputeReferenceFresnel;
using ludus::renderer_tests::Divide;
using ludus::renderer_tests::GetSquaredMagnitude;
using ludus::renderer_tests::WrapPhase;

constexpr float64 RADIANS_PER_DEGREE = math::kPi / 180;
constexpr float32 MEASUREMENT_TOLERANCE = 2e-6F;
/// MEASUREMENT_TOLERANCE for comparisons of binary64 readings with the Rayleigh references.
constexpr float64 RAYLEIGH_MEASUREMENT_TOLERANCE = 2e-6;
constexpr float64 FRESNEL_TOLERANCE = 2e-5;
constexpr float64 PHASE_TOLERANCE_RADIANS = 1e-4;
constexpr float64 GLASS_INDEX = 1.5;
constexpr float32 GLASS_ETA = static_cast<float32>(GLASS_INDEX);

float64 Widen(float32 value) noexcept
{
    return static_cast<float64>(value);
}
math::Vector3 MakeDirection(float64 x, float64 y, float64 z) noexcept
{
    const float64 length = math::Sqrt(x * x + y * y + z * z);
    return {static_cast<float32>(x / length), static_cast<float32>(y / length), static_cast<float32>(z / length)};
}
} // namespace

TEST_CASE("Two ideal linear polarizers obey Malus's law", "[renderer][wave-polarization]")
{
    // Unpolarized light passes a polarizer along world x, travels along +z and meets an analyzer at theta.
    const math::Vector3 propagationWorld{0, 0, 1};
    const math::Vector3 lightAxisWorld{1, 0, 0};
    constexpr int32 STEP_DEGREES = 15;
    constexpr int32 HALF_TURN_DEGREES = 180;
    for (int32 degrees = 0; degrees <= HALF_TURN_DEGREES; degrees += STEP_DEGREES)
    {
        const float64 theta = degrees * RADIANS_PER_DEGREE;
        CAPTURE(degrees);
        const internal::WavePolarization analyzer =
            internal::MakeWaveSensorPolarization(propagationWorld,
                                                 MakeDirection(math::Cos(theta), math::Sin(theta), 0),
                                                 true);
        const float64 expected = 0.5 * math::Cos(theta) * math::Cos(theta);
        CHECK(math::Abs(internal::MeasureWaveLinearPolarizer(analyzer, lightAxisWorld) -
                        static_cast<float32>(expected)) <= MEASUREMENT_TOLERANCE);
        // Either polarizer alone halves unpolarized light.
        CHECK(math::Abs(internal::MeasureWaveUnpolarized(analyzer) - 0.5F) <= MEASUREMENT_TOLERANCE);
        const internal::WavePolarization sensor =
            internal::MakeWaveSensorPolarization(propagationWorld, MakeDirection(math::Cos(theta), 0, 1), false);
        CHECK(math::Abs(internal::MeasureWaveLinearPolarizer(sensor, lightAxisWorld) - 0.5F) <= MEASUREMENT_TOLERANCE);
    }
    // A polarizer along the propagation has no transverse orientation: like the average over its orientations, it
    // passes half of unpolarized light, the limit of every nearby axis. So does such an analyzer.
    const internal::WavePolarization sensor = internal::MakeWaveSensorPolarization(propagationWorld, {1, 0, 0}, false);
    CHECK(internal::MeasureWaveLinearPolarizer(sensor, propagationWorld) == 0.5F);
    CHECK(internal::MeasureWaveLinearPolarizer(sensor, -propagationWorld) == 0.5F);
    const internal::WavePolarization alongAnalyzer =
        internal::MakeWaveSensorPolarization(propagationWorld, propagationWorld, true);
    CHECK(internal::MeasureWaveUnpolarized(alongAnalyzer) == 0.5F);
    CHECK(internal::MeasureWaveLinearPolarizer(alongAnalyzer, lightAxisWorld) == 0.25F);
}

TEST_CASE("Fresnel reflection at Brewster's angle reflects only s-polarized light", "[renderer][wave-polarization]")
{
    // Light falls on glass (normal +z) in the xz plane and reflects towards the sensor along `reflected`; s is the y
    // axis and the reflected p axis lies in the xz plane across the reflected direction.
    const math::Vector3 normalWorld{0, 0, 1};
    const float64 brewster = math::Atan2(GLASS_INDEX, 1.0);
    constexpr float64 OFF_BREWSTER_DEGREES[]{10, 30, 70, 85};
    const auto measure = [&](float64 incidentRadians, bool isParallel) {
        const float64 sine = math::Sin(incidentRadians);
        const float64 cosine = math::Cos(incidentRadians);
        const math::Vector3 incidentWorld = MakeDirection(sine, 0, -cosine);
        const math::Vector3 reflectedWorld = MakeDirection(sine, 0, cosine);
        const math::Vector3 analyzerWorld =
            isParallel == true ? MakeDirection(cosine, 0, -sine) : math::Vector3{0, 1, 0};
        internal::WavePolarization state = internal::MakeWaveSensorPolarization(reflectedWorld, analyzerWorld, true);
        internal::ScatterWavePolarization(
            state,
            incidentWorld,
            normalWorld,
            internal::MakeWaveDielectricMueller(static_cast<float32>(cosine), GLASS_ETA, false, false, true),
            1);
        return Widen(internal::MeasureWaveUnpolarized(state));
    };
    // The normalized Mueller matrix is an ideal s polarizer: b = -1 and no cross term.
    const math::Vector4 mueller =
        internal::MakeWaveDielectricMueller(static_cast<float32>(math::Cos(brewster)), GLASS_ETA, false, false, true);
    CHECK(math::Abs(Widen(mueller.Y) + 1) <= FRESNEL_TOLERANCE);
    CHECK(math::Abs(Widen(mueller.Z)) <= FRESNEL_TOLERANCE);
    CHECK(math::Abs(Widen(mueller.W)) <= FRESNEL_TOLERANCE);
    // Relative to the unpolarized reflection that the scalar throughput carries, an analyzer across the plane of
    // incidence passes everything and one in it passes nothing.
    CHECK(measure(brewster, true) <= FRESNEL_TOLERANCE);
    CHECK(math::Abs(measure(brewster, false) - 1) <= FRESNEL_TOLERANCE);
    for (const float64 degrees : OFF_BREWSTER_DEGREES)
    {
        CAPTURE(degrees);
        Complex64 perpendicular;
        Complex64 parallel;
        ComputeReferenceFresnel(degrees * RADIANS_PER_DEGREE, {GLASS_INDEX, 0}, perpendicular, parallel);
        const float64 reflectanceP = GetSquaredMagnitude(parallel);
        const float64 reflectanceS = GetSquaredMagnitude(perpendicular);
        CHECK(math::Abs(measure(degrees * RADIANS_PER_DEGREE, true) - reflectanceP / (reflectanceP + reflectanceS)) <=
              FRESNEL_TOLERANCE);
        CHECK(math::Abs(measure(degrees * RADIANS_PER_DEGREE, false) - reflectanceS / (reflectanceP + reflectanceS)) <=
              FRESNEL_TOLERANCE);
    }
}

TEST_CASE("A conductor's reflection keeps the amplitude ratio and relative phase of r_p / r_s",
          "[renderer][wave-polarization]")
{
    // Issue #2282's copper control at the helper level: a copper-like index at 633 nm, at two oblique angles. The
    // ellipsometric angles are tan(psi) = |r_p / r_s| and delta = arg(r_p / r_s); the normalized Mueller matrix
    // stores (1 + b) / (1 - b) = tan(psi)^2 and c + i d = r_s conj(r_p) / a, so delta = atan2(-d, c).
    const math::Vector2 copper{ludus::renderer_tests::COPPER_INDEX_REAL, ludus::renderer_tests::COPPER_INDEX_IMAGINARY};
    constexpr float64 ANGLES_DEGREES[]{45, 70};
    for (const float64 degrees : ANGLES_DEGREES)
    {
        CAPTURE(degrees);
        const float64 incident = degrees * RADIANS_PER_DEGREE;
        Complex64 perpendicular;
        Complex64 parallel;
        ComputeReferenceFresnel(incident, {Widen(copper.X), Widen(copper.Y)}, perpendicular, parallel);
        const Complex64 ratio = Divide(parallel, perpendicular);
        const float64 expectedTangent = math::Sqrt(GetSquaredMagnitude(ratio));
        const float64 expectedPhase = math::Atan2(ratio.Imaginary, ratio.Real);
        math::Vector2 helperPerpendicular;
        math::Vector2 helperParallel;
        internal::ComputeWaveFresnelCoefficients(static_cast<float32>(math::Cos(incident)),
                                                 copper,
                                                 helperPerpendicular,
                                                 helperParallel);
        CHECK(math::Abs(Widen(helperPerpendicular.X) - perpendicular.Real) <= FRESNEL_TOLERANCE);
        CHECK(math::Abs(Widen(helperPerpendicular.Y) - perpendicular.Imaginary) <= FRESNEL_TOLERANCE);
        CHECK(math::Abs(Widen(helperParallel.X) - parallel.Real) <= FRESNEL_TOLERANCE);
        CHECK(math::Abs(Widen(helperParallel.Y) - parallel.Imaginary) <= FRESNEL_TOLERANCE);
        const math::Vector4 mueller =
            internal::MakeWaveConductorMueller(static_cast<float32>(math::Cos(incident)), copper);
        const float64 b = Widen(mueller.Y);
        CHECK(math::Abs(math::Sqrt((1 + b) / (1 - b)) - expectedTangent) <= FRESNEL_TOLERANCE);
        const float64 phase = math::Atan2(-static_cast<float64>(mueller.W), static_cast<float64>(mueller.Z));
        CAPTURE(phase, expectedPhase);
        CHECK(math::Abs(WrapPhase(phase - expectedPhase)) <= PHASE_TOLERANCE_RADIANS);
        // The unpolarized control: a, the mean reflectance, is what the scalar throughput carries.
        CHECK(math::Abs(math::Sqrt(1 - b * b) -
                        2 * math::Sqrt(GetSquaredMagnitude(perpendicular) * GetSquaredMagnitude(parallel)) /
                            (GetSquaredMagnitude(perpendicular) + GetSquaredMagnitude(parallel))) <= FRESNEL_TOLERANCE);
    }
}

namespace
{
/// The binary64 complex index of `spectrum` at `wavelengthNanometers`, interpolated linearly between its tabulated
/// samples (content::scene_format::conductor_spectrum.h); the wavelength must lie inside the table.
Complex64 InterpolateTabulatedIndex(format::ConductorSpectrum spectrum, float64 wavelengthNanometers)
{
    const usize tag = static_cast<usize>(spectrum) - 1;
    const usize first = format::LUDUS_CONDUCTOR_SPECTRUM_FIRST_SAMPLE[tag];
    const usize last = first + format::LUDUS_CONDUCTOR_SPECTRUM_SAMPLES[tag] - 1;
    for (usize sample = first; sample < last; ++sample)
    {
        const float64 lower = Widen(format::LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[sample]);
        const float64 upper = Widen(format::LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[sample + 1]);
        if (wavelengthNanometers >= lower && wavelengthNanometers <= upper)
        {
            const float64 t = (wavelengthNanometers - lower) / (upper - lower);
            const float64 lowerReal = Widen(format::LUDUS_CONDUCTOR_SPECTRUM_REAL[sample]);
            const float64 lowerExtinction = Widen(format::LUDUS_CONDUCTOR_SPECTRUM_EXTINCTION[sample]);
            return {lowerReal + (Widen(format::LUDUS_CONDUCTOR_SPECTRUM_REAL[sample + 1]) - lowerReal) * t,
                    lowerExtinction +
                        (Widen(format::LUDUS_CONDUCTOR_SPECTRUM_EXTINCTION[sample + 1]) - lowerExtinction) * t};
        }
    }
    FAIL("wavelength outside the tabulated range");
    return {};
}
} // namespace

TEST_CASE("Measured conductor spectra give the tabulated reflectance and r_p / r_s phase at each wavelength",
          "[renderer][wave-polarization]")
{
    // Issue #2955: the Fresnel terms of spectral polarimetric transport take a measured metal's complex index at the
    // path's wavelength. Every check compares the binary32 helpers, fed by ComputeConductorSpectrumIndex, with the
    // textbook Fresnel equations evaluated in binary64 on the tabulated n + i k: at every tabulated wavelength inside
    // 380-780 nm, where the table is exact, and between samples, where both interpolate linearly.
    constexpr format::ConductorSpectrum SPECTRA[]{format::ConductorSpectrum::Silver,
                                                  format::ConductorSpectrum::Aluminium,
                                                  format::ConductorSpectrum::Gold,
                                                  format::ConductorSpectrum::Copper};
    constexpr usize BETWEEN_SAMPLES_COUNT = 7;
    constexpr StaticArray<float64, BETWEEN_SAMPLES_COUNT> BETWEEN_SAMPLES_NANOMETERS{
        {405, 450, 532.5, 589, 633, 700, 775}};
    constexpr float64 ANGLES_DEGREES[]{30, 60, 75};
    for (const format::ConductorSpectrum spectrum : SPECTRA)
    {
        CAPTURE(format::GetConductorSpectrumName(spectrum));
        const usize tag = static_cast<usize>(spectrum) - 1;
        const usize first = format::LUDUS_CONDUCTOR_SPECTRUM_FIRST_SAMPLE[tag];
        usize wavelengthCount = 0;
        StaticArray<float64, format::LUDUS_CONDUCTOR_SPECTRUM_MAX_SAMPLES + BETWEEN_SAMPLES_COUNT> wavelengths{};
        for (usize sample = first; sample < first + format::LUDUS_CONDUCTOR_SPECTRUM_SAMPLES[tag]; ++sample)
        {
            const float32 wavelength = format::LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[sample];
            if (wavelength >= format::LUDUS_CONDUCTOR_SPECTRUM_MINIMUM_NANOMETERS &&
                wavelength <= format::LUDUS_CONDUCTOR_SPECTRUM_MAXIMUM_NANOMETERS)
            {
                wavelengths[wavelengthCount++] = Widen(wavelength);
            }
        }
        for (const float64 wavelength : BETWEEN_SAMPLES_NANOMETERS)
        {
            wavelengths[wavelengthCount++] = wavelength;
        }
        for (usize i = 0; i < wavelengthCount; ++i)
        {
            const float64 wavelength = wavelengths[i];
            CAPTURE(wavelength);
            const Complex64 tabulated = InterpolateTabulatedIndex(spectrum, wavelength);
            const format::ConductorIndex index =
                format::ComputeConductorSpectrumIndex(spectrum, static_cast<float32>(wavelength));
            const math::Vector2 eta{index.Real, index.Extinction};
            // Normal incidence: R = ((n - 1)^2 + k^2) / ((n + 1)^2 + k^2) for both polarizations.
            const float64 normalReflectance =
                ((tabulated.Real - 1) * (tabulated.Real - 1) + tabulated.Imaginary * tabulated.Imaginary) /
                ((tabulated.Real + 1) * (tabulated.Real + 1) + tabulated.Imaginary * tabulated.Imaginary);
            math::Vector2 helperPerpendicular;
            math::Vector2 helperParallel;
            internal::ComputeWaveFresnelCoefficients(1, eta, helperPerpendicular, helperParallel);
            CHECK(math::Abs(Widen(math::Dot(helperPerpendicular, helperPerpendicular)) - normalReflectance) <=
                  FRESNEL_TOLERANCE);
            CHECK(math::Abs(Widen(math::Dot(helperParallel, helperParallel)) - normalReflectance) <= FRESNEL_TOLERANCE);
            for (const float64 degrees : ANGLES_DEGREES)
            {
                CAPTURE(degrees);
                const float64 incident = degrees * RADIANS_PER_DEGREE;
                const float32 cosine = static_cast<float32>(math::Cos(incident));
                Complex64 perpendicular;
                Complex64 parallel;
                ComputeReferenceFresnel(incident, tabulated, perpendicular, parallel);
                internal::ComputeWaveFresnelCoefficients(cosine, eta, helperPerpendicular, helperParallel);
                CHECK(math::Abs(Widen(math::Dot(helperPerpendicular, helperPerpendicular)) -
                                GetSquaredMagnitude(perpendicular)) <= FRESNEL_TOLERANCE);
                CHECK(math::Abs(Widen(math::Dot(helperParallel, helperParallel)) - GetSquaredMagnitude(parallel)) <=
                      FRESNEL_TOLERANCE);
                // psi and delta of r_p / r_s through the normalized Mueller matrix, as for the RGB copper control.
                const Complex64 ratio = Divide(parallel, perpendicular);
                const math::Vector4 mueller = internal::MakeWaveConductorMueller(cosine, eta);
                const float64 b = Widen(mueller.Y);
                CHECK(math::Abs(math::Sqrt((1 + b) / (1 - b)) - math::Sqrt(GetSquaredMagnitude(ratio))) <=
                      FRESNEL_TOLERANCE);
                const float64 phase = math::Atan2(-Widen(mueller.W), Widen(mueller.Z));
                const float64 expectedPhase = math::Atan2(ratio.Imaginary, ratio.Real);
                CAPTURE(phase, expectedPhase);
                CHECK(math::Abs(WrapPhase(phase - expectedPhase)) <= PHASE_TOLERANCE_RADIANS);
            }
        }
    }
}

TEST_CASE("The reference wave index reads a measured spectrum only at a spectral path's wavelength",
          "[renderer][wave-polarization]")
{
    // The declared fallback: RGB-authored conductors, and every conductor under RGB transport, keep the channel
    // means of Eta and K, so their polarimetric output is unchanged by the spectrum tables.
    constexpr float32 GREEN_NANOMETERS = 550;
    constexpr format::MaterialModel MODELS[]{format::MaterialModel::Conductor,
                                             format::MaterialModel::DiffuseConductorMix};
    for (const format::MaterialModel model : MODELS)
    {
        CAPTURE(static_cast<uint32>(model));
        ludus::graphics::renderer::ReferenceBsdf bsdf;
        bsdf.Metallic = 1;
        bsdf.Scattering.Model = model;
        bsdf.Scattering.AlphaU = .1F;
        bsdf.Scattering.AlphaV = .1F;
        bsdf.Scattering.Eta = {{.2F, .9F, 1.1F}};
        bsdf.Scattering.K = {{3.9F, 2.4F, 2.2F}};
        const math::Vector2 rgb{(.2F + .9F + 1.1F) / 3, (3.9F + 2.4F + 2.2F) / 3};
        bsdf.WavelengthNanometers = GREEN_NANOMETERS;
        const math::Vector2 authored = internal::GetReferenceWaveIndex(bsdf);
        CHECK(math::Abs(authored.X - rgb.X) <= MEASUREMENT_TOLERANCE);
        CHECK(math::Abs(authored.Y - rgb.Y) <= MEASUREMENT_TOLERANCE);

        format::SetConductorSpectrumRgbIndex(format::ConductorSpectrum::Gold, bsdf.Scattering);
        bsdf.Scattering.IndexSpectrum = format::ConductorSpectrum::Gold;
        const format::ConductorIndex gold =
            format::ComputeConductorSpectrumIndex(format::ConductorSpectrum::Gold, GREEN_NANOMETERS);
        const math::Vector2 spectral = internal::GetReferenceWaveIndex(bsdf);
        CHECK(spectral.X == gold.Real);
        CHECK(spectral.Y == gold.Extinction);
        bsdf.WavelengthNanometers = 0;
        const math::Vector2 rgbTransport = internal::GetReferenceWaveIndex(bsdf);
        CHECK(math::Abs(rgbTransport.X - (bsdf.Scattering.Eta[0] + bsdf.Scattering.Eta[1] + bsdf.Scattering.Eta[2]) /
                                             3) <= MEASUREMENT_TOLERANCE);
        CHECK(math::Abs(rgbTransport.Y - (bsdf.Scattering.K[0] + bsdf.Scattering.K[1] + bsdf.Scattering.K[2]) / 3) <=
              MEASUREMENT_TOLERANCE);
    }
}

TEST_CASE("A smooth conductor is a delta mirror with the unpolarized Fresnel reflectance",
          "[renderer][wave-polarization]")
{
    // Issue #2953: optical captures treat a Conductor below LUDUS_SMOOTH_INTERFACE_ALPHA as a delta mirror
    // (polarimetric-wave-tracing.md, "Smooth conductors"). Its sample is the mirror direction, weighted per channel by
    // (|r_s|^2 + |r_p|^2) / 2 of an independent binary64 evaluation.
    namespace format = ludus::content::scene_format;
    ludus::graphics::renderer::ReferenceBsdf bsdf;
    bsdf.Scattering.Model = format::MaterialModel::Conductor;
    bsdf.Scattering.AlphaU = format::MIN_MATERIAL_ALPHA;
    bsdf.Scattering.AlphaV = format::MIN_MATERIAL_ALPHA;
    CHECK(internal::IsReferenceSmoothConductor(bsdf.Scattering) == true);
    // The threshold is exclusive, and either rough axis makes the lobe rough.
    bsdf.Scattering.AlphaV = format::LUDUS_SMOOTH_INTERFACE_ALPHA;
    CHECK(internal::IsReferenceSmoothConductor(bsdf.Scattering) == false);
    bsdf.Scattering.AlphaU = format::LUDUS_SMOOTH_INTERFACE_ALPHA;
    bsdf.Scattering.AlphaV = format::MIN_MATERIAL_ALPHA;
    CHECK(internal::IsReferenceSmoothConductor(bsdf.Scattering) == false);
    bsdf.Scattering.AlphaU = format::MIN_MATERIAL_ALPHA;
    bsdf.Scattering.Model = format::MaterialModel::Dielectric;
    CHECK(internal::IsReferenceSmoothConductor(bsdf.Scattering) == false);
    bsdf.Scattering.Model = format::MaterialModel::Conductor;

    // Copper in red, an aluminium-like index in green and a weakly absorbing index in blue.
    bsdf.Scattering.Eta = {{ludus::renderer_tests::COPPER_INDEX_REAL, 1.2F, 1.5F}};
    bsdf.Scattering.K = {{ludus::renderer_tests::COPPER_INDEX_IMAGINARY, 7.0F, 0.01F}};
    const math::Vector3 normal{0, 0, 1};
    for (const float64 degrees : {0.0, 45.0, 70.0, 85.0})
    {
        CAPTURE(degrees);
        const float64 incident = degrees * RADIANS_PER_DEGREE;
        const math::Vector3 view = MakeDirection(math::Sin(incident), 0, math::Cos(incident));
        const ludus::graphics::renderer::ReferenceBsdfSample sample =
            internal::SampleReferenceSmoothConductor(bsdf, normal, view);
        REQUIRE(sample.Accepted == true);
        CHECK(sample.IsSpecular == true);
        CHECK(math::Abs(Widen(sample.Direction.X) + math::Sin(incident)) <= FRESNEL_TOLERANCE);
        CHECK(math::Abs(Widen(sample.Direction.Y)) <= FRESNEL_TOLERANCE);
        CHECK(math::Abs(Widen(sample.Direction.Z) - math::Cos(incident)) <= FRESNEL_TOLERANCE);
        const StaticArray<float32, 3> weights{{sample.Weight.X, sample.Weight.Y, sample.Weight.Z}};
        for (usize channel = 0; channel < weights.GetSize(); ++channel)
        {
            Complex64 perpendicular;
            Complex64 parallel;
            ComputeReferenceFresnel(incident,
                                    {Widen(bsdf.Scattering.Eta[channel]), Widen(bsdf.Scattering.K[channel])},
                                    perpendicular,
                                    parallel);
            const float64 reflectance = (GetSquaredMagnitude(perpendicular) + GetSquaredMagnitude(parallel)) / 2;
            CAPTURE(channel, weights[channel], reflectance);
            CHECK(math::Abs(Widen(weights[channel]) - reflectance) <= FRESNEL_TOLERANCE);
        }
    }
    // A view below the surface has no mirror sample.
    const ludus::graphics::renderer::ReferenceBsdfSample below =
        internal::SampleReferenceSmoothConductor(bsdf, normal, MakeDirection(1, 0, -1));
    CHECK(below.Accepted == false);
}

TEST_CASE("Glass events follow the Fresnel equations for solid and thin glass", "[renderer][wave-polarization]")
{
    constexpr float64 INCIDENT_DEGREES = 40;
    const float64 incident = INCIDENT_DEGREES * RADIANS_PER_DEGREE;
    const float32 cosine = static_cast<float32>(math::Cos(incident));
    Complex64 perpendicular;
    Complex64 parallel;
    ComputeReferenceFresnel(incident, {GLASS_INDEX, 0}, perpendicular, parallel);
    const float64 reflectanceS = GetSquaredMagnitude(perpendicular);
    const float64 reflectanceP = GetSquaredMagnitude(parallel);
    const float64 transmittanceS = 1 - reflectanceS;
    const float64 transmittanceP = 1 - reflectanceP;
    const auto checkMueller = [](math::Vector4 actual, float64 a, float64 b, float64 c, float64 d) {
        CAPTURE(actual.X, actual.Y, actual.Z, actual.W, a, b, c, d);
        CHECK(actual.X == 1);
        CHECK(math::Abs(Widen(actual.Y) - b / a) <= FRESNEL_TOLERANCE);
        CHECK(math::Abs(Widen(actual.Z) - c / a) <= FRESNEL_TOLERANCE);
        CHECK(math::Abs(Widen(actual.W) - d / a) <= FRESNEL_TOLERANCE);
    };
    const float64 cross = perpendicular.Real * parallel.Real + perpendicular.Imaginary * parallel.Imaginary;
    // Solid glass: transmission keeps sqrt(T_s T_p) as its cross term.
    checkMueller(internal::MakeWaveDielectricMueller(cosine, GLASS_ETA, false, false, false),
                 (transmittanceP + transmittanceS) / 2,
                 (transmittanceP - transmittanceS) / 2,
                 math::Sqrt(transmittanceS * transmittanceP),
                 0);
    // Thin glass: incoherent internal reflections per polarization, and the cross term of every order.
    const float64 series = 1 - reflectanceS * reflectanceP;
    const float64 thinReflectanceS = 2 * reflectanceS / (1 + reflectanceS);
    const float64 thinReflectanceP = 2 * reflectanceP / (1 + reflectanceP);
    checkMueller(internal::MakeWaveDielectricMueller(cosine, GLASS_ETA, true, false, true),
                 (thinReflectanceP + thinReflectanceS) / 2,
                 (thinReflectanceP - thinReflectanceS) / 2,
                 cross * (1 + transmittanceS * transmittanceP / series),
                 0);
    const float64 thinTransmittanceS = (1 - reflectanceS) / (1 + reflectanceS);
    const float64 thinTransmittanceP = (1 - reflectanceP) / (1 + reflectanceP);
    checkMueller(internal::MakeWaveDielectricMueller(cosine, GLASS_ETA, true, false, false),
                 (thinTransmittanceP + thinTransmittanceS) / 2,
                 (thinTransmittanceP - thinTransmittanceS) / 2,
                 transmittanceS * transmittanceP / series,
                 0);
    // Total internal reflection inside solid glass reflects both polarizations fully, with a relative phase.
    const math::Vector4 internalReflection = internal::MakeWaveDielectricMueller(
        static_cast<float32>(math::Cos(INCIDENT_DEGREES * 1.5 * RADIANS_PER_DEGREE)),
        GLASS_ETA,
        false,
        true,
        true);
    CHECK(math::Abs(Widen(internalReflection.Y)) <= FRESNEL_TOLERANCE);
    CHECK(math::Abs(Widen(internalReflection.Z * internalReflection.Z + internalReflection.W * internalReflection.W) -
                    1) <= FRESNEL_TOLERANCE);
    CHECK(math::Abs(internalReflection.W) > 0.1F);
}

TEST_CASE("One unpolarized event keeps the scalar measurement", "[renderer][wave-polarization]")
{
    // The scalar throughput carries each event's unpolarized value, so an unpolarized sensor reads one after any
    // single event, polarizing or not, and an ideal depolarizer forgets an analyzer.
    const math::Vector3 normalWorld = MakeDirection(0.2, -0.1, 1);
    const math::Vector3 incidentWorld = MakeDirection(0.6, 0.3, -0.7);
    const math::Vector3 outgoingWorld = MakeDirection(-0.3, 0.5, 0.8);
    const math::Vector4 muellers[]{
        internal::MakeWaveConductorMueller(0.4F, {0.27F, 3.41F}),
        internal::MakeWaveDielectricMueller(0.3F, GLASS_ETA, false, false, true),
        internal::MakeWaveDielectricMueller(0.3F, GLASS_ETA, true, false, false),
    };
    constexpr float32 WEIGHTS[]{0, 0.3F, 1};
    for (const math::Vector4& mueller : muellers)
    {
        for (const float32 weight : WEIGHTS)
        {
            CAPTURE(mueller.Y, mueller.Z, mueller.W, weight);
            internal::WavePolarization sensor = internal::MakeWaveSensorPolarization(outgoingWorld, {1, 0, 0}, false);
            internal::ScatterWavePolarization(sensor, incidentWorld, normalWorld, mueller, weight);
            CHECK(internal::MeasureWaveUnpolarized(sensor) == 1);
            internal::WavePolarization analyzer = internal::MakeWaveSensorPolarization(outgoingWorld, {0, 1, 0}, true);
            internal::ScatterWavePolarization(analyzer, incidentWorld, normalWorld, mueller, 0);
            CHECK(analyzer.Covector.X == 0.5F);
            CHECK(analyzer.Covector.Y == 0);
            CHECK(analyzer.Covector.Z == 0);
            CHECK(analyzer.Covector.W == 0);
        }
    }
}

TEST_CASE("A measurement does not depend on the covector's frame", "[renderer][wave-polarization]")
{
    // The same analyzer expressed in a frame turned by phi, through the same two events, measures the same
    // polarized light: the rotation into each event's s/p frame is consistent.
    const math::Vector3 outgoingWorld = MakeDirection(0.1, 0.2, 1);
    const math::Vector3 firstIncidentWorld = MakeDirection(0.7, -0.2, -0.6);
    const math::Vector3 firstNormalWorld = MakeDirection(-0.3, 0.1, 1);
    const math::Vector3 secondIncidentWorld = MakeDirection(-0.4, 0.8, 0.3);
    const math::Vector3 secondNormalWorld = MakeDirection(-0.6, 0.2, -0.5);
    const math::Vector3 lightAxisWorld = MakeDirection(0.3, 1, -0.2);
    const math::Vector4 first = internal::MakeWaveConductorMueller(0.5F, {0.27F, 3.41F});
    const math::Vector4 second = internal::MakeWaveDielectricMueller(0.6F, GLASS_ETA, false, false, true);
    const auto measure = [&](internal::WavePolarization state) {
        internal::ScatterWavePolarization(state, firstIncidentWorld, firstNormalWorld, first, 1);
        internal::ScatterWavePolarization(state, secondIncidentWorld, secondNormalWorld, second, 0.75F);
        return internal::MeasureWaveLinearPolarizer(state, lightAxisWorld);
    };
    const internal::WavePolarization analyzer =
        internal::MakeWaveSensorPolarization(outgoingWorld, MakeDirection(1, -0.4, 0), true);
    const float32 expected = measure(analyzer);
    CHECK(expected > 0.01F);
    constexpr int32 STEP_DEGREES = 37;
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
        CHECK(math::Abs(measure(turned) - expected) <= MEASUREMENT_TOLERANCE);
    }
}

TEST_CASE("Polarizers obey Malus's law through a mirror at normal incidence", "[renderer][wave-polarization]")
{
    // At normal incidence the plane of incidence is undefined: the sensor looks straight at the mirror, so the
    // incident direction, the normal and the propagation are parallel and the event falls back to the frame's own y
    // axis. A mirror keeps linear polarization, so crossed polarizers still extinguish the light.
    const math::Vector3 normalWorld{0, 0, 1};
    const math::Vector3 lightAxisWorld{1, 0, 0};
    const math::Vector4 mirror = internal::MakeWaveConductorMueller(1, {0.27F, 3.41F});
    constexpr int32 STEP_DEGREES = 30;
    constexpr int32 HALF_TURN_DEGREES = 180;
    for (int32 degrees = 0; degrees <= HALF_TURN_DEGREES; degrees += STEP_DEGREES)
    {
        const float64 theta = degrees * RADIANS_PER_DEGREE;
        CAPTURE(degrees);
        internal::WavePolarization analyzer =
            internal::MakeWaveSensorPolarization(normalWorld,
                                                 MakeDirection(math::Cos(theta), math::Sin(theta), 0),
                                                 true);
        internal::ScatterWavePolarization(analyzer, -normalWorld, normalWorld, mirror, 1);
        CHECK(math::IsFinite(analyzer.Covector.X) == true);
        CHECK(math::Abs(math::Length(analyzer.AxisWorld) - 1) <= MEASUREMENT_TOLERANCE);
        const float64 expected = 0.5 * math::Cos(theta) * math::Cos(theta);
        CHECK(math::Abs(internal::MeasureWaveLinearPolarizer(analyzer, lightAxisWorld) -
                        static_cast<float32>(expected)) <= MEASUREMENT_TOLERANCE);
    }
}

TEST_CASE("Gulbrandsen's index reproduces its normal reflectance", "[renderer][wave-polarization]")
{
    constexpr float32 REFLECTANCES[]{0.04F, 0.3F, 0.6F, 0.9F};
    for (const float32 reflectance : REFLECTANCES)
    {
        CAPTURE(reflectance);
        const math::Vector2 eta = internal::ConvertWaveReflectanceToIndex(reflectance);
        const float64 n = Widen(eta.X);
        const float64 kappa = Widen(eta.Y);
        const float64 normal = ((n - 1) * (n - 1) + kappa * kappa) / ((n + 1) * (n + 1) + kappa * kappa);
        CHECK(math::Abs(normal - Widen(reflectance)) <= FRESNEL_TOLERANCE);
    }
}

TEST_CASE("A zero relative index gives finite Fresnel coefficients", "[renderer][wave-polarization]")
{
    // Materials without an interface (diffuse ones in steinberg-physical-optics) pass eta = 0: no transmitted wave,
    // so f_ss = 1 and f_pp = -1 rather than a division by zero.
    constexpr float32 COSINE = .5F;
    math::Vector2 perpendicular;
    math::Vector2 parallel;
    internal::ComputeWaveFresnelCoefficients(COSINE, {0, 0}, perpendicular, parallel);
    CHECK(perpendicular.X == 1);
    CHECK(perpendicular.Y == 0);
    CHECK(parallel.X == -1);
    CHECK(parallel.Y == 0);
}

TEST_CASE("Jones connections scatter the measurement like ideal polarizers and rotators",
          "[renderer][wave-polarization][wave-conducting]")
{
    // A connection's Jones matrix [[I + L, D + R], [D - R, I - L]] in the frame (x, y) about +z. Light from a polarizer
    // at phi crosses the connection and meets an analyzer at theta; the measurement times the returned transmission is
    // the physical fraction.
    const math::Vector3 propagationWorld{0, 0, 1};
    const math::Vector3 axisXWorld{1, 0, 0};
    constexpr int32 STEP_DEGREES = 30;
    constexpr int32 HALF_TURN_DEGREES = 180;
    // An isotropic connection with field u transmits |u|^2 and keeps the polarization.
    const internal::WaveJonesMatrix isotropic{ .Isotropic = {0.6F, -0.3F} };
    // An ideal linear polarizer along x: [[1, 0], [0, 0]].
    const internal::WaveJonesMatrix polarizer{ .Isotropic = {0.5F, 0}, .Linear = {0.5F, 0} };
    // A quarter-turn rotator: [[0, 1], [-1, 0]].
    const internal::WaveJonesMatrix rotator{ .Rotation = {1, 0} };
    for (int32 analyzerDegrees = 0; analyzerDegrees <= HALF_TURN_DEGREES; analyzerDegrees += STEP_DEGREES)
    {
        for (int32 lightDegrees = 0; lightDegrees <= HALF_TURN_DEGREES; lightDegrees += STEP_DEGREES)
        {
            const float64 theta = analyzerDegrees * RADIANS_PER_DEGREE;
            const float64 phi = lightDegrees * RADIANS_PER_DEGREE;
            CAPTURE(analyzerDegrees, lightDegrees);
            const math::Vector3 lightAxisWorld = MakeDirection(math::Cos(phi), math::Sin(phi), 0);
            const internal::WavePolarization analyzer =
                internal::MakeWaveSensorPolarization(propagationWorld,
                                                     MakeDirection(math::Cos(theta), math::Sin(theta), 0),
                                                     true);
            const auto measure = [&](const internal::WaveJonesMatrix& jones) {
                internal::WavePolarization state = analyzer;
                const float32 transmission = internal::ScatterWaveJonesPolarization(state, jones, axisXWorld);
                return Widen(transmission) * Widen(internal::MeasureWaveLinearPolarizer(state, lightAxisWorld));
            };
            const float64 cosineTheta = math::Cos(theta);
            const float64 sineTheta = math::Sin(theta);
            const float64 cosinePhi = math::Cos(phi);
            const float64 sinePhi = math::Sin(phi);
            const float64 malus = math::Cos(theta - phi) * math::Cos(theta - phi);
            const float64 fieldPower = 0.6 * 0.6 + 0.3 * 0.3;
            CHECK(math::Abs(measure(isotropic) - 0.5 * fieldPower * malus) <= Widen(MEASUREMENT_TOLERANCE));
            CHECK(math::Abs(measure(polarizer) - 0.5 * cosineTheta * cosineTheta * cosinePhi * cosinePhi) <=
                  Widen(MEASUREMENT_TOLERANCE));
            // The rotator turns light by a quarter turn, so the analyzer sees the light's perpendicular component.
            const float64 crossed = cosineTheta * sinePhi - sineTheta * cosinePhi;
            CHECK(math::Abs(measure(rotator) - 0.5 * crossed * crossed) <= Widen(MEASUREMENT_TOLERANCE));
        }
    }
    // A connection that transmits nothing returns zero and leaves the measurement unchanged.
    internal::WavePolarization state = internal::MakeWaveSensorPolarization(propagationWorld, axisXWorld, true);
    const internal::WavePolarization original = state;
    CHECK(internal::ScatterWaveJonesPolarization(state, internal::WaveJonesMatrix{}, axisXWorld) == 0);
    CHECK(state.Covector.X == original.Covector.X);
    CHECK(state.Covector.Y == original.Covector.Y);
    CHECK(state.Covector.Z == original.Covector.Z);
    CHECK(state.Covector.W == original.Covector.W);
}

namespace
{
namespace testing = ludus::graphics::renderer::testing;
using internal::WavePhaseModel;

/// The camera's readings of one Rayleigh case through the transport: unpolarized or analyzed, of natural or polarized
/// light.
testing::RayleighReadings MeasureRayleighTransport(const testing::RayleighCase& rayleighCase)
{
    testing::RayleighReadings result;
    for (const bool hasAnalyzer : {false, true})
    {
        internal::WavePolarization state = internal::MakeWaveSensorPolarization(rayleighCase.ScatteredWorld,
                                                                                rayleighCase.AnalyzerAxisWorld,
                                                                                hasAnalyzer);
        internal::ScatterWavePhasePolarization(state, rayleighCase.IncidentWorld, WavePhaseModel::Rayleigh);
        const float64 unpolarized = Widen(internal::MeasureWaveUnpolarized(state));
        const float64 polarized = Widen(internal::MeasureWaveLinearPolarizer(state, rayleighCase.LightAxisWorld));
        if (hasAnalyzer == true)
        {
            result.Analyzer = unpolarized;
            result.Both = polarized;
        }
        else
        {
            result.Unpolarized = unpolarized;
            result.LightPolarizer = polarized;
        }
    }
    return result;
}
} // namespace

TEST_CASE("Rayleigh single scattering has the analytic degree of polarization", "[renderer][wave-polarization]")
{
    // Natural light travels along +z and scatters by theta in the xz plane towards the camera. An analyzer in the
    // scattering plane reads I_par = cos^2 / (1 + cos^2) and one across it I_perp = 1 / (1 + cos^2), so the degree of
    // polarization (I_perp - I_par) / (I_perp + I_par) = sin^2 theta / (1 + cos^2 theta), and the scattered light is
    // polarized across the scattering plane.
    constexpr int32 STEP_DEGREES = 5;
    constexpr int32 HALF_TURN_DEGREES = 180;
    constexpr float64 RAYLEIGH_PHASE_SCALE = 3.0 / (16.0 * math::kPi);
    const math::Vector3 incidentWorld{0, 0, 1};
    for (int32 degrees = 0; degrees <= HALF_TURN_DEGREES; degrees += STEP_DEGREES)
    {
        CAPTURE(degrees);
        const float64 theta = degrees * RADIANS_PER_DEGREE;
        const float64 cosine = math::Cos(theta);
        const float64 sine = math::Sin(theta);
        const math::Vector3 scatteredWorld = MakeDirection(sine, 0, cosine);
        const auto measure = [&](math::Vector3 analyzerWorld, bool hasAnalyzer) {
            internal::WavePolarization state =
                internal::MakeWaveSensorPolarization(scatteredWorld, analyzerWorld, hasAnalyzer);
            internal::ScatterWavePhasePolarization(state, incidentWorld, WavePhaseModel::Rayleigh);
            CHECK(math::Abs(math::Length(state.AxisWorld) - 1) <= MEASUREMENT_TOLERANCE);
            CHECK(state.PropagationWorld == incidentWorld);
            return Widen(internal::MeasureWaveUnpolarized(state));
        };
        const float64 parallel = measure(MakeDirection(cosine, 0, -sine), true);
        const float64 perpendicular = measure({0, 1, 0}, true);
        const float64 diagonal = measure(MakeDirection(cosine, 1, -sine), true);
        const float64 cosineSquared = cosine * cosine;
        CHECK(math::Abs(parallel - cosineSquared / (1 + cosineSquared)) <= RAYLEIGH_MEASUREMENT_TOLERANCE);
        CHECK(math::Abs(perpendicular - 1 / (1 + cosineSquared)) <= RAYLEIGH_MEASUREMENT_TOLERANCE);
        // Rayleigh scattering of natural light is linearly polarized along the s or p axis: S2 = 0.
        CHECK(math::Abs(diagonal - 0.5) <= RAYLEIGH_MEASUREMENT_TOLERANCE);
        // The unpolarized sensor reads one: the scalar throughput carries the phase function.
        CHECK(math::Abs(measure({0, 1, 0}, false) - 1) <= RAYLEIGH_MEASUREMENT_TOLERANCE);
        const float64 degreeOfPolarization = (perpendicular - parallel) / (perpendicular + parallel);
        CHECK(math::Abs(degreeOfPolarization - sine * sine / (1 + cosineSquared)) <=
              2 * RAYLEIGH_MEASUREMENT_TOLERANCE);
        const float32 phase = internal::EvaluateWavePhase(WavePhaseModel::Rayleigh, static_cast<float32>(cosine));
        CHECK(math::Abs(Widen(phase) - RAYLEIGH_PHASE_SCALE * (1 + cosineSquared)) <=
              RAYLEIGH_MEASUREMENT_TOLERANCE * RAYLEIGH_PHASE_SCALE);
    }
    // At 90 degrees the light is completely polarized.
    const internal::WavePolarization fullyPolarized = [&] {
        internal::WavePolarization state = internal::MakeWaveSensorPolarization({1, 0, 0}, {0, 0, 1}, true);
        internal::ScatterWavePhasePolarization(state, incidentWorld, WavePhaseModel::Rayleigh);
        return state;
    }();
    CHECK(internal::MeasureWaveUnpolarized(fullyPolarized) <= MEASUREMENT_TOLERANCE);
}

TEST_CASE("Rayleigh scattering matches the induced dipole in any frame", "[renderer][wave-polarization]")
{
    const StaticArray<testing::RayleighCase, testing::RAYLEIGH_CASE_COUNT> cases = testing::MakeRayleighCases();
    for (usize index = 0; index < cases.GetSize(); ++index)
    {
        CAPTURE(index);
        const testing::RayleighReadings expected = testing::MeasureRayleighDipole(cases[index]);
        const testing::RayleighReadings actual = MeasureRayleighTransport(cases[index]);
        CHECK(math::Abs(actual.Unpolarized - expected.Unpolarized) <= 2 * RAYLEIGH_MEASUREMENT_TOLERANCE);
        CHECK(math::Abs(actual.LightPolarizer - expected.LightPolarizer) <= 2 * RAYLEIGH_MEASUREMENT_TOLERANCE);
        CHECK(math::Abs(actual.Analyzer - expected.Analyzer) <= 2 * RAYLEIGH_MEASUREMENT_TOLERANCE);
        CHECK(math::Abs(actual.Both - expected.Both) <= 2 * RAYLEIGH_MEASUREMENT_TOLERANCE);
    }
}

TEST_CASE("Two Rayleigh events match the induced dipoles' chain", "[renderer][wave-polarization]")
{
    // Light polarized along e scatters at a first sphere towards a second and from it towards the camera: each event
    // projects the field across its scattered propagation, and the analyzer reads (a . f)^2 of the result. Each event
    // is normalized by (1 + cos^2) / 2. The frames of the two events differ, so this checks the rotation between them.
    constexpr float64 LARGEST_SCATTERING_COSINE = 0.99;
    const StaticArray<testing::RayleighCase, testing::RAYLEIGH_CASE_COUNT> cases = testing::MakeRayleighCases();
    usize checked = 0;
    for (usize index = 0; index + 1 < testing::RAYLEIGH_RANDOM_CASE_COUNT; ++index)
    {
        CAPTURE(index);
        const testing::RayleighCase& first = cases[index];
        const math::Vector3 cameraWorld = cases[index + 1].ScatteredWorld;
        const math::Vector3d incident = testing::WidenRayleighDirection(first.IncidentWorld);
        const math::Vector3d middle = testing::WidenRayleighDirection(first.ScatteredWorld);
        const math::Vector3d camera = testing::WidenRayleighDirection(cameraWorld);
        const float64 secondCosine = math::Dot(middle, camera);
        if (math::Abs(secondCosine) > LARGEST_SCATTERING_COSINE)
        {
            continue;
        }
        ++checked;
        const float64 firstCosine = math::Dot(incident, middle);
        const float64 normalization = 4 / ((1 + firstCosine * firstCosine) * (1 + secondCosine * secondCosine));
        const math::Vector3d polarization =
            testing::ProjectRayleighAxis(testing::WidenRayleighDirection(first.LightAxisWorld), incident);
        const math::Vector3d analyzer =
            testing::ProjectRayleighAxis(testing::WidenRayleighDirection(first.AnalyzerAxisWorld), camera);
        const math::Vector3d afterFirst = polarization - middle * math::Dot(polarization, middle);
        const math::Vector3d afterSecond = afterFirst - camera * math::Dot(afterFirst, camera);
        const float64 analyzed = math::Dot(analyzer, afterSecond);
        const float64 expectedBoth = normalization * 0.5 * analyzed * analyzed;
        const float64 expectedPolarized = normalization * 0.5 * math::Dot(afterSecond, afterSecond);
        for (const bool hasAnalyzer : {false, true})
        {
            internal::WavePolarization state =
                internal::MakeWaveSensorPolarization(cameraWorld, first.AnalyzerAxisWorld, hasAnalyzer);
            internal::ScatterWavePhasePolarization(state, first.ScatteredWorld, WavePhaseModel::Rayleigh);
            internal::ScatterWavePhasePolarization(state, first.IncidentWorld, WavePhaseModel::Rayleigh);
            const float64 measured = Widen(internal::MeasureWaveLinearPolarizer(state, first.LightAxisWorld));
            CHECK(math::Abs(measured - (hasAnalyzer == true ? expectedBoth : expectedPolarized)) <=
                  4 * RAYLEIGH_MEASUREMENT_TOLERANCE);
        }
    }
    CHECK(checked > testing::RAYLEIGH_RANDOM_CASE_COUNT / 2);
}

TEST_CASE("Volume phase functions integrate to one over the sphere", "[renderer][wave-polarization]")
{
    // Composite Simpson's rule over the cosine: the solid angle of a band is 2 pi d(cos theta).
    constexpr int32 INTERVALS = 512;
    constexpr float64 SIMPSON_ODD_WEIGHT = 4;
    constexpr float64 SIMPSON_THIRD = 1.0 / 3.0;
    constexpr float64 NORMALIZATION_TOLERANCE = 1e-6;
    for (const WavePhaseModel model : {WavePhaseModel::Depolarizing, WavePhaseModel::Rayleigh})
    {
        CAPTURE(static_cast<uint32>(model));
        const float64 step = 2.0 / INTERVALS;
        float64 sum = 0;
        for (int32 i = 0; i <= INTERVALS; ++i)
        {
            const float64 weight = i == 0 || i == INTERVALS ? 1 : i % 2 == 1 ? SIMPSON_ODD_WEIGHT : 2;
            sum += weight * Widen(internal::EvaluateWavePhase(model, static_cast<float32>(-1 + i * step)));
        }
        CHECK(math::Abs(2 * math::kPi * sum * step * SIMPSON_THIRD - 1) <= NORMALIZATION_TOLERANCE);
    }
    // Rayleigh's matrix is the identity forward and a mirror's diag(1, 1, -1, -1) backward.
    CHECK(internal::MakeWavePhaseMueller(WavePhaseModel::Rayleigh, 1) == math::Vector4{1, 0, 1, 0});
    CHECK(internal::MakeWavePhaseMueller(WavePhaseModel::Rayleigh, -1) == math::Vector4{1, 0, -1, 0});
    CHECK(internal::MakeWavePhaseMueller(WavePhaseModel::Rayleigh, 0) == math::Vector4{1, -1, 0, 0});
}

TEST_CASE("The depolarizing phase model keeps the depolarizing results", "[renderer][wave-polarization]")
{
    // The depolarizing model is the transport's existing ideal depolarizer, which a surface event applies to its
    // depolarized share (ScatterWavePolarization with polarizingWeight 0). Selecting it must give those covectors bit
    // for bit, whatever polarization the path carries.
    constexpr float32 ISOTROPIC_PHASE = static_cast<float32>(0.25 / math::kPi);
    const StaticArray<testing::RayleighCase, testing::RAYLEIGH_CASE_COUNT> cases = testing::MakeRayleighCases();
    for (usize index = 0; index < cases.GetSize(); ++index)
    {
        CAPTURE(index);
        const testing::RayleighCase& rayleighCase = cases[index];
        // A polarized covector: the analyzer after one Rayleigh event.
        internal::WavePolarization state =
            internal::MakeWaveSensorPolarization(rayleighCase.ScatteredWorld, rayleighCase.AnalyzerAxisWorld, true);
        internal::ScatterWavePhasePolarization(state, rayleighCase.IncidentWorld, WavePhaseModel::Rayleigh);
        internal::WavePolarization volume = state;
        internal::WavePolarization surface = state;
        internal::ScatterWavePhasePolarization(volume, rayleighCase.LightAxisWorld, WavePhaseModel::Depolarizing);
        internal::ScatterWavePolarization(surface,
                                          rayleighCase.LightAxisWorld,
                                          rayleighCase.AnalyzerAxisWorld,
                                          internal::MakeWaveConductorMueller(.5F, {.2F, 3}),
                                          0);
        CHECK(volume.Covector == math::Vector4{state.Covector.X, 0, 0, 0});
        CHECK(volume.Covector == surface.Covector);
        CHECK(volume.PropagationWorld == rayleighCase.LightAxisWorld);
        CHECK(internal::MeasureWaveUnpolarized(volume) == internal::MeasureWaveUnpolarized(state));
        CHECK(math::Abs(internal::EvaluateWavePhase(WavePhaseModel::Depolarizing, rayleighCase.IncidentWorld.Z) -
                        ISOTROPIC_PHASE) <= MEASUREMENT_TOLERANCE * ISOTROPIC_PHASE);
    }
}

TEST_CASE("Glass transmission reaches its analytic limit at grazing incidence", "[renderer][wave-polarization]")
{
    // Issue #2954: towards grazing incidence T_s and T_p vanish like cos_i with T_p / T_s -> eta^2, so solid glass
    // tends to b = (eta^2 - 1) / (eta^2 + 1) and c = 2 eta / (eta^2 + 1), and thin glass, whose T / (1 + R) halves
    // both, to the same b and c = 4 eta^2 / (eta^2 + 1)^2. Computing T as 1 - R lost these limits to cancellation:
    // at cos_i = 1e-7 solid glass read b = 0.29, and below 1e-8 the identity.
    const float64 etaSquared = GLASS_INDEX * GLASS_INDEX;
    const float64 limitB = (etaSquared - 1) / (etaSquared + 1);
    const float64 solidLimitC = 2 * GLASS_INDEX / (etaSquared + 1);
    const float64 thinLimitC = 4 * etaSquared / ((etaSquared + 1) * (etaSquared + 1));
    constexpr float32 GRAZING_COSINES[]{0, 1e-30F, 1e-12F, 1e-8F, 1e-7F, 1e-6F};
    // The deviation from the limit grows like cos_i; at 1e-6 it is below 2e-6.
    constexpr float64 LIMIT_TOLERANCE = 2e-6;
    for (const float32 cosine : GRAZING_COSINES)
    {
        CAPTURE(cosine);
        const math::Vector4 solid = internal::MakeWaveDielectricMueller(cosine, GLASS_ETA, false, false, false);
        CHECK(math::Abs(Widen(solid.Y) - limitB) <= LIMIT_TOLERANCE);
        CHECK(math::Abs(Widen(solid.Z) - solidLimitC) <= LIMIT_TOLERANCE);
        CHECK(solid.W == 0);
        const math::Vector4 thin = internal::MakeWaveDielectricMueller(cosine, GLASS_ETA, true, false, false);
        CHECK(math::Abs(Widen(thin.Y) - limitB) <= LIMIT_TOLERANCE);
        CHECK(math::Abs(Widen(thin.Z) - thinLimitC) <= LIMIT_TOLERANCE);
        CHECK(thin.W == 0);
    }
    // Beyond the critical angle inside glass there is no transmitted wave; the placeholder is the identity.
    const math::Vector4 beyondCritical = internal::MakeWaveDielectricMueller(0.5F, GLASS_ETA, false, true, false);
    CHECK(beyondCritical.Y == 0);
    CHECK(beyondCritical.Z == 1);
}

namespace
{
/// Binary32 helpers against the binary64 forward transport; polarimetric-wave-tracing.md declares the bound.
constexpr float64 SWEEP_MEASUREMENT_TOLERANCE = 2e-6;
constexpr float64 SWEEP_MUELLER_TOLERANCE = 2e-6;
/// Turns of the sensor's frame for the frame-independence checks.
constexpr int32 TURN_STEP_DEGREES = 37;
constexpr int32 FULL_TURN_DEGREES = 360;

bool IsFiniteState(const internal::WavePolarization& state) noexcept
{
    return math::IsFinite(state.Covector) == true && math::IsFinite(state.AxisWorld) == true &&
           math::IsFinite(state.PropagationWorld) == true;
}
} // namespace

TEST_CASE("The polarimetric sweep matches a binary64 forward transport from normal to grazing incidence",
          "[renderer][wave-polarization]")
{
    // Issue #2954. Every event the transport builds (conductor and rough reflection, solid glass reflected and
    // refracted from either side, thin glass, a slab relay and total internal reflection followed by a conductor) at
    // incidence angles from normal to grazing, including both sides of each frame switch of ScatterWavePolarization,
    // between polarizers across and along the propagation. Agreement with the continuous reference on both sides of
    // every switch bounds any jump there by twice the tolerance; the steps between neighbouring angles are checked as
    // well.
    const Array<sweep::SweepCase> cases = sweep::MakeSweepCases();
    REQUIRE(cases.GetSize() > 0);
    usize referenced = 0;
    float64 worstMeasurement = 0;
    float64 worstMueller = 0;
    float64 previousMeasurement = 0;
    float64 previousReference = 0;
    float64 previousTolerance = 0;
    uint32 previousGroup = static_cast<uint32>(-1);
    for (const sweep::SweepCase& sweepCase : cases)
    {
        CAPTURE(sweepCase.Group,
                static_cast<uint32>(sweepCase.Geometry),
                static_cast<uint32>(sweepCase.Polarizers),
                sweepCase.SweepAngleRadians);
        internal::WavePolarization state;
        const float32 measurement = sweep::MeasureSweepCase(sweepCase, {1, 0}, state);
        REQUIRE(IsFiniteState(state) == true);
        REQUIRE(math::IsFinite(measurement) == true);
        CHECK(math::Abs(math::Length(state.AxisWorld) - 1) <= MEASUREMENT_TOLERANCE);
        CHECK(math::Abs(math::Dot(state.AxisWorld, state.PropagationWorld)) <= MEASUREMENT_TOLERANCE);
        CHECK(measurement >= 0);
        CHECK(measurement <= 1 + MEASUREMENT_TOLERANCE);
        if (sweep::HasReference(sweepCase) == false)
        {
            previousGroup = static_cast<uint32>(-1);
            continue;
        }
        ++referenced;
        const float64 tolerance = sweep::GetConditionedTolerance(sweepCase, SWEEP_MEASUREMENT_TOLERANCE);
        for (usize index = 0; index < sweepCase.EventCount; ++index)
        {
            const math::Vector4 mueller = sweep::MakeSweepMueller(sweepCase.Events[index]);
            const sweep::ReferenceMueller expected = sweep::ComputeReferenceMueller(sweepCase.Events[index]);
            CAPTURE(index, mueller.Y, mueller.Z, mueller.W, expected.B, expected.C, expected.D);
            const float64 error = math::Max(
                math::Abs(Widen(mueller.Y) - expected.B),
                math::Max(math::Abs(Widen(mueller.Z) - expected.C), math::Abs(Widen(mueller.W) - expected.D)));
            const float64 muellerTolerance = sweep::GetConditionedTolerance(sweepCase, SWEEP_MUELLER_TOLERANCE);
            if (muellerTolerance == SWEEP_MUELLER_TOLERANCE)
            {
                worstMueller = math::Max(worstMueller, error);
            }
            CHECK(error <= muellerTolerance);
        }
        const float64 reference = sweep::ComputeReferenceMeasurement(sweepCase);
        CAPTURE(measurement, reference, tolerance);
        const float64 error = math::Abs(Widen(measurement) - reference);
        if (tolerance == SWEEP_MEASUREMENT_TOLERANCE)
        {
            worstMeasurement = math::Max(worstMeasurement, error);
        }
        CHECK(error <= tolerance);
        if (sweepCase.Group == previousGroup)
        {
            CHECK(math::Abs((Widen(measurement) - previousMeasurement) - (reference - previousReference)) <=
                  tolerance + previousTolerance);
        }
        previousGroup = sweepCase.Group;
        previousMeasurement = Widen(measurement);
        previousReference = reference;
        previousTolerance = tolerance;
    }
    CAPTURE(cases.GetSize(), referenced, worstMeasurement, worstMueller);
    CHECK(referenced > cases.GetSize() / 2);
    SUCCEED("worst measurement and Mueller errors recorded");
}

TEST_CASE("The polarimetric sweep does not depend on the sensor's frame or the world's orientation",
          "[renderer][wave-polarization]")
{
    // Issue #2954: the same physical sensor expressed in a frame turned by phi measures the same light through every
    // sweep case, and so does the whole setup turned rigidly, which moves MakeWavePolarizationAxis's world helper axis.
    const Array<sweep::SweepCase> cases = sweep::MakeSweepCases();
    // A rigid rotation by 0.7 radians about a skew axis (Rodrigues).
    const math::Vector3d rotationAxis = sweep::MakeUnit({0.4, -0.7, 0.3});
    constexpr float64 ROTATION_RADIANS = 0.7;
    const auto rotate = [&](math::Vector3 value) {
        const math::Vector3d widened = sweep::Widen(value);
        const float64 cosine = math::Cos(ROTATION_RADIANS);
        const float64 sine = math::Sin(ROTATION_RADIANS);
        return sweep::Narrow(widened * cosine + math::Cross(rotationAxis, widened) * sine +
                             rotationAxis * (math::Dot(rotationAxis, widened) * (1 - cosine)));
    };
    float64 worstTurn = 0;
    float64 worstRotation = 0;
    for (const sweep::SweepCase& sweepCase : cases)
    {
        CAPTURE(sweepCase.Group,
                static_cast<uint32>(sweepCase.Geometry),
                static_cast<uint32>(sweepCase.Polarizers),
                sweepCase.SweepAngleRadians);
        internal::WavePolarization state;
        const float32 expected = sweep::MeasureSweepCase(sweepCase, {1, 0}, state);
        for (int32 degrees = TURN_STEP_DEGREES; degrees < FULL_TURN_DEGREES; degrees += TURN_STEP_DEGREES)
        {
            const float64 phi = degrees * RADIANS_PER_DEGREE;
            const float32 turned =
                sweep::MeasureSweepCase(sweepCase,
                                        {static_cast<float32>(math::Cos(phi)), static_cast<float32>(math::Sin(phi))},
                                        state);
            CAPTURE(degrees, expected, turned);
            REQUIRE(IsFiniteState(state) == true);
            const float64 error = math::Abs(Widen(turned) - Widen(expected));
            worstTurn = math::Max(worstTurn, error);
            CHECK(error <= SWEEP_MEASUREMENT_TOLERANCE);
        }
        sweep::SweepCase rotated = sweepCase;
        rotated.AnalyzerAxisWorld = rotate(sweepCase.AnalyzerAxisWorld);
        rotated.LightAxisWorld = rotate(sweepCase.LightAxisWorld);
        for (usize index = 0; index < sweepCase.EventCount; ++index)
        {
            sweep::SweepEvent& event = rotated.Events[index];
            event.IncidentWorld = rotate(event.IncidentWorld);
            event.NormalWorld = rotate(event.NormalWorld);
            event.OutgoingWorld = rotate(event.OutgoingWorld);
        }
        // Rounding the turned directions may move an axis that lay along a propagation off it; keep those exact.
        if (sweepCase.Polarizers == sweep::SweepPolarizers::AnalyzerAlongPropagation)
        {
            rotated.AnalyzerAxisWorld = rotated.Events[rotated.EventCount - 1].OutgoingWorld;
        }
        if (sweepCase.Polarizers == sweep::SweepPolarizers::PolarizerAlongPropagation)
        {
            rotated.LightAxisWorld = -rotated.Events[0].IncidentWorld;
        }
        const float32 turnedWorld = sweep::MeasureSweepCase(rotated, {1, 0}, state);
        CAPTURE(expected, turnedWorld);
        REQUIRE(IsFiniteState(state) == true);
        const float64 error = math::Abs(Widen(turnedWorld) - Widen(expected));
        worstRotation = math::Max(worstRotation, error);
        CHECK(error <= SWEEP_MEASUREMENT_TOLERANCE);
    }
    CAPTURE(worstTurn, worstRotation);
    SUCCEED("worst frame errors recorded");
}
