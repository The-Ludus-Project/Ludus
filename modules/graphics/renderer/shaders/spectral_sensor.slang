// Generated from spectral_sensor.lusl by the Ludus LUSL compiler; do not edit.
#pragma once
// clang-format off
// Spectral camera shared by the steinberg-plt, steinberg-physical-optics and wave-tracing templates and by spectral
// reference captures: wavelengths, the camera's three channel sensitivities and an RGB-to-spectrum uplift for the
// scene's linear RGB emissions and reflectances. spectral_sensor.cpp is the CPU oracle's twin; both read the
// constants of spectral_sensor_layout.h, so the templates' images and the reference captures compare directly.
// Thanks to Chris Wyman, Peter-Pike Sloan and Peter Shirley, "Simple Analytic Approximations to the CIE XYZ
// Color Matching Functions", JCGT 2(2), 2013, https://jcgt.org/published/0002/02/01/ : EvaluateCieXyz1931 is
// their multi-lobe piecewise-Gaussian fit of the CIE 1931 2-degree observer.
// Thanks to Alexander Wilkie, Sehera Nawaz, Marc Droske, Andrea Weidlich and Johannes Hanika, "Hero
// Wavelength Spectral Sampling", Computer Graphics Forum 33(4), EGSR 2014, https://doi.org/10.1111/cgf.12419 :
// SampleWavelengthNanometers rotates one uniform draw into equally spaced wavelengths over the range, as their
// hero wavelength does. Each rotated wavelength is itself uniform, so estimates that use several of them average
// their estimates; they do not use the paper's spectral MIS, because every estimate samples its wavelength with the
// same density.
//
// The camera is a three-channel sensor with nonnegative sensitivities: the fit's linear sRGB (D65)
// colour-matching functions with their negative lobes removed, each scaled so that a unit equal-energy
// spectrum over [380, 780] nm reads (1, 1, 1). Renderer accumulation rejects negative samples; this sensor
// never produces one. It maps saturated spectral colours that lie outside the sRGB gamut inside it.
//
// The uplift turns a linear RGB triple into a piecewise-constant spectrum over three bands, [380, 490),
// [490, 580) and [580, 780] nm. The band values are the inverse of the sensor's band-integral matrix applied to
// the triple, so the sensor reads the triple back exactly and white becomes a flat spectrum. A band value below
// zero, which only strongly saturated colours need, is clamped to zero, which breaks the round trip for them.
// The sensor scale and the uplift rows were integrated from the fit with the midpoint rule at 0.001 nm steps.
#include "spectral_sensor_layout.h"
#line 31 "spectral_sensor.lusl"
static const float SPECTRUM_WAVELENGTH_MINIMUM_NANOMETERS = 380.0f;
static const float SPECTRUM_WAVELENGTH_MAXIMUM_NANOMETERS = 780.0f;
static const float SPECTRUM_WAVELENGTH_RANGE_NANOMETERS = SPECTRUM_WAVELENGTH_MAXIMUM_NANOMETERS - SPECTRUM_WAVELENGTH_MINIMUM_NANOMETERS;
#line 36 "spectral_sensor.lusl"
static const uint SPECTRUM_HERO_WAVELENGTH_COUNT = 4u;
#line 38 "spectral_sensor.lusl"
static const float SPECTRUM_GREEN_BAND_MINIMUM_NANOMETERS = 490.0f;
static const float SPECTRUM_RED_BAND_MINIMUM_NANOMETERS = 580.0f;
#line 41 "spectral_sensor.lusl"
static const float3x3 SPECTRUM_XYZ_TO_LINEAR_SRGB = float3x3(3.2404542f, -1.5371385f, -0.4985314f, -0.9692660f, 1.8760108f, 0.0415560f, 0.0556434f, -0.2040259f, 1.0572252f);
#line 51 "spectral_sensor.lusl"
static const float3 SPECTRUM_SENSOR_SCALE = float3(0.00567609944f, 0.00866659498f, 0.00914758626f);
#line 54 "spectral_sensor.lusl"
static const float3 SPECTRUM_UPLIFT_RED_BAND = float3(1.22711003f, -0.174578626f, -0.0525314062f);
#line 57 "spectral_sensor.lusl"
static const float3 SPECTRUM_UPLIFT_GREEN_BAND = float3(-0.116550276f, 1.15365767f, -0.0371073909f);
#line 60 "spectral_sensor.lusl"
static const float3 SPECTRUM_UPLIFT_BLUE_BAND = float3(0.00536857538f, -0.0531401414f, 1.04777157f);
#line 65 "spectral_sensor.lusl"
float EvaluatePiecewiseGaussian(float wavelengthNanometers, float meanNanometers, float lowerDeviationNanometers, float upperDeviationNanometers)
{
#line 70 "spectral_sensor.lusl"
    float deviation = (wavelengthNanometers < meanNanometers) ? lowerDeviationNanometers : upperDeviationNanometers;
    float t = (wavelengthNanometers - meanNanometers) / deviation;
    return exp(((-0.5f) * t) * t);
}
#line 76 "spectral_sensor.lusl"
float3 EvaluateCieXyz1931(float wavelengthNanometers)
{
    float x = ((1.056f * EvaluatePiecewiseGaussian(wavelengthNanometers, 599.8f, 37.9f, 31.0f)) + (0.362f * EvaluatePiecewiseGaussian(wavelengthNanometers, 442.0f, 16.0f, 26.7f))) + ((-0.065f) * EvaluatePiecewiseGaussian(wavelengthNanometers, 501.1f, 20.4f, 26.2f));
#line 90 "spectral_sensor.lusl"
    float y = (0.821f * EvaluatePiecewiseGaussian(wavelengthNanometers, 568.8f, 46.9f, 40.5f)) + (0.286f * EvaluatePiecewiseGaussian(wavelengthNanometers, 530.9f, 16.3f, 31.1f));
#line 98 "spectral_sensor.lusl"
    float z = (1.217f * EvaluatePiecewiseGaussian(wavelengthNanometers, 437.0f, 11.8f, 36.0f)) + (0.681f * EvaluatePiecewiseGaussian(wavelengthNanometers, 459.0f, 26.0f, 13.8f));
#line 106 "spectral_sensor.lusl"
    return float3(x, y, z);
}
#line 110 "spectral_sensor.lusl"
float3 EvaluateSensorSensitivity(float wavelengthNanometers)
{
    return max(mul(SPECTRUM_XYZ_TO_LINEAR_SRGB, EvaluateCieXyz1931(wavelengthNanometers)), float3(0.0f)) * SPECTRUM_SENSOR_SCALE;
}
#line 117 "spectral_sensor.lusl"
float EvaluateUpliftedSpectrum(float3 linearRgb, float wavelengthNanometers)
{
    float3 band = SPECTRUM_UPLIFT_BLUE_BAND;
    if (wavelengthNanometers >= SPECTRUM_RED_BAND_MINIMUM_NANOMETERS)
    {
#line 121 "spectral_sensor.lusl"
        band = SPECTRUM_UPLIFT_RED_BAND;
    }
    else
    {
#line 122 "spectral_sensor.lusl"
        if (wavelengthNanometers >= SPECTRUM_GREEN_BAND_MINIMUM_NANOMETERS)
        {
#line 123 "spectral_sensor.lusl"
            band = SPECTRUM_UPLIFT_GREEN_BAND;
        }
    }
#line 124 "spectral_sensor.lusl"
    return max(dot(band, linearRgb), 0.0f);
}
#line 129 "spectral_sensor.lusl"
float SampleWavelengthNanometers(float randomValue, uint heroIndex)
{
    float fraction = frac(randomValue + (float(heroIndex) / float(SPECTRUM_HERO_WAVELENGTH_COUNT)));
    return SPECTRUM_WAVELENGTH_MINIMUM_NANOMETERS + (fraction * SPECTRUM_WAVELENGTH_RANGE_NANOMETERS);
}
#line 136 "spectral_sensor.lusl"
float3 ConvertSpectralRadiance(float spectralRadiance, float wavelengthNanometers)
{
    return (spectralRadiance * EvaluateSensorSensitivity(wavelengthNanometers)) * SPECTRUM_WAVELENGTH_RANGE_NANOMETERS;
}
// clang-format on
