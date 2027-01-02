#pragma once

// Measured complex indices of refraction n(lambda) + i k(lambda) of common metals, shared by the cooker, the CPU
// reference oracle and shader code (material.h includes this header in both languages). A Conductor or
// DiffuseConductorMix material names one through MaterialScattering::IndexSpectrum; polarimetric wave tracing then
// takes its Fresnel terms from the index at each traced wavelength instead of the channel mean of its RGB Eta and K.
// See "Spectral conductor indices" in docs/development/polarimetric-wave-tracing.md.
//
// Each table keeps the measured samples, unchanged, from the last one at or below
// LUDUS_CONDUCTOR_SPECTRUM_MINIMUM_NANOMETERS to the first one at or above LUDUS_CONDUCTOR_SPECTRUM_MAXIMUM_NANOMETERS,
// with vacuum wavelengths in nanometres. ComputeConductorSpectrumIndex interpolates n and k linearly in wavelength
// between neighbouring samples and holds the end samples outside them, so it reproduces every tabulated pair exactly.
// Thanks to the authors of the data, as tabulated in Mikhail Polyanskiy's refractiveindex.info database (public
// domain, CC0 1.0; https://github.com/polyanskiy/refractiveindex.info-database, data/main/<metal>/nk):
// - Silver, gold and copper: P. B. Johnson and R. W. Christy, "Optical Constants of the Noble Metals", Physical
//   Review B 6(12), 4370-4379, 1972, https://doi.org/10.1103/PhysRevB.6.4370 (room-temperature films).
// - Aluminium: A. D. Rakic, "Algorithm for the determination of intrinsic optical constants of metal films:
//   application to aluminum", Applied Optics 34(22), 4755-4767, 1995, https://doi.org/10.1364/AO.34.004755.

#ifdef __cplusplus
#    include <ludus/foundation/base/types.h>

#    include <string_view>
namespace ludus::content::scene_format
{
/// Integer representation of the ConductorSpectrum wire tags, also consumed by Slang.
using ConductorSpectrumTag = foundation::uint32;
/// Binary32 scalar representation of the measured tables, shared with Slang.
using ConductorSpectrumScalar = foundation::float32;
#else
typedef uint ConductorSpectrumTag;
typedef float ConductorSpectrumScalar;
#endif

/// No measured index: the material's RGB Eta and K are its only index (the RGB-authored fallback).
static const ConductorSpectrumTag LUDUS_CONDUCTOR_SPECTRUM_NONE = 0;
/// Silver, Johnson and Christy 1972.
static const ConductorSpectrumTag LUDUS_CONDUCTOR_SPECTRUM_SILVER = 1;
/// Aluminium, Rakic 1995.
static const ConductorSpectrumTag LUDUS_CONDUCTOR_SPECTRUM_ALUMINIUM = 2;
/// Gold, Johnson and Christy 1972.
static const ConductorSpectrumTag LUDUS_CONDUCTOR_SPECTRUM_GOLD = 3;
/// Copper, Johnson and Christy 1972.
static const ConductorSpectrumTag LUDUS_CONDUCTOR_SPECTRUM_COPPER = 4;
/// Number of measured spectra; tags 1 to this count name one.
static const ConductorSpectrumTag LUDUS_CONDUCTOR_SPECTRUM_MEASURED_COUNT = 4;
/// Total measured samples over every spectrum.
static const ConductorSpectrumTag LUDUS_CONDUCTOR_SPECTRUM_SAMPLE_COUNT = 60;
/// Most samples of one spectrum: the bound of ComputeConductorSpectrumIndex's search.
static const ConductorSpectrumTag LUDUS_CONDUCTOR_SPECTRUM_MAX_SAMPLES = 16;
/// Shortest wavelength each table covers, in nanometres: the spectral sensor's range minimum.
static const ConductorSpectrumScalar LUDUS_CONDUCTOR_SPECTRUM_MINIMUM_NANOMETERS = 380.0F;
/// Longest wavelength each table covers, in nanometres: the spectral sensor's range maximum.
static const ConductorSpectrumScalar LUDUS_CONDUCTOR_SPECTRUM_MAXIMUM_NANOMETERS = 780.0F;
/// Wavelengths, in nanometres, at which the cooker reads a measured spectrum into a material's red, green and blue
/// Eta and K channels when the material does not author them (SetConductorSpectrumRgbIndex in material.h).
static const ConductorSpectrumScalar LUDUS_CONDUCTOR_SPECTRUM_RED_NANOMETERS = 630.0F;
/// Green channel wavelength of SetConductorSpectrumRgbIndex, in nanometres.
static const ConductorSpectrumScalar LUDUS_CONDUCTOR_SPECTRUM_GREEN_NANOMETERS = 532.0F;
/// Blue channel wavelength of SetConductorSpectrumRgbIndex, in nanometres.
static const ConductorSpectrumScalar LUDUS_CONDUCTOR_SPECTRUM_BLUE_NANOMETERS = 465.0F;
/// Channels of an RGB index; the declared fallback is their mean.
static const ConductorSpectrumScalar LUDUS_CONDUCTOR_SPECTRUM_RGB_CHANNELS = 3.0F;

/// First sample of each measured spectrum, by tag minus one.
static const ConductorSpectrumTag LUDUS_CONDUCTOR_SPECTRUM_FIRST_SAMPLE[LUDUS_CONDUCTOR_SPECTRUM_MEASURED_COUNT] = {
    0,
    16,
    28,
    44,
};
/// Sample count of each measured spectrum, by tag minus one.
static const ConductorSpectrumTag LUDUS_CONDUCTOR_SPECTRUM_SAMPLES[LUDUS_CONDUCTOR_SPECTRUM_MEASURED_COUNT] = {
    16,
    12,
    16,
    16,
};
// clang-format off: eight samples per line, one block per spectrum.
/// Vacuum wavelength of each sample in nanometres, strictly increasing within a spectrum.
static const ConductorSpectrumScalar LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[LUDUS_CONDUCTOR_SPECTRUM_SAMPLE_COUNT] = {
    // Silver
    367.9F, 381.5F, 397.4F, 413.3F, 430.5F, 450.9F, 471.4F, 495.9F,
    520.9F, 548.6F, 582.1F, 616.8F, 659.5F, 704.5F, 756.0F, 821.1F,
    // Aluminium
    364.66F, 413.28F, 442.8F, 476.87F, 516.6F, 563.57F, 619.93F, 652.25F,
    688.81F, 729.32F, 774.91F, 794.78F,
    // Gold
    367.9F, 381.5F, 397.4F, 413.3F, 430.5F, 450.9F, 471.4F, 495.9F,
    520.9F, 548.6F, 582.1F, 616.8F, 659.5F, 704.5F, 756.0F, 821.1F,
    // Copper
    367.9F, 381.5F, 397.4F, 413.3F, 430.5F, 450.9F, 471.4F, 495.9F,
    520.9F, 548.6F, 582.1F, 616.8F, 659.5F, 704.5F, 756.0F, 821.1F,
};
// clang-format on
// clang-format off: eight samples per line, one block per spectrum.
/// Real part n of each sample's index.
static const ConductorSpectrumScalar LUDUS_CONDUCTOR_SPECTRUM_REAL[LUDUS_CONDUCTOR_SPECTRUM_SAMPLE_COUNT] = {
    // Silver
    0.07F, 0.05F, 0.05F, 0.05F, 0.04F, 0.04F, 0.05F, 0.05F,
    0.05F, 0.06F, 0.05F, 0.06F, 0.05F, 0.04F, 0.03F, 0.04F,
    // Aluminium
    0.39877F, 0.52135F, 0.6079F, 0.7278F, 0.8734F, 1.0728F, 1.366F, 1.5724F,
    1.8301F, 2.1606F, 2.6154F, 2.7675F,
    // Gold
    1.48F, 1.46F, 1.47F, 1.46F, 1.45F, 1.38F, 1.31F, 1.04F,
    0.62F, 0.43F, 0.29F, 0.21F, 0.14F, 0.13F, 0.14F, 0.16F,
    // Copper
    1.36F, 1.33F, 1.32F, 1.28F, 1.25F, 1.24F, 1.25F, 1.22F,
    1.18F, 1.02F, 0.7F, 0.3F, 0.22F, 0.21F, 0.24F, 0.26F,
};
// clang-format on
// clang-format off: eight samples per line, one block per spectrum.
/// Extinction coefficient k of each sample's index.
static const ConductorSpectrumScalar LUDUS_CONDUCTOR_SPECTRUM_EXTINCTION[LUDUS_CONDUCTOR_SPECTRUM_SAMPLE_COUNT] = {
    // Silver
    1.657F, 1.864F, 2.07F, 2.275F, 2.462F, 2.657F, 2.869F, 3.093F,
    3.324F, 3.586F, 3.858F, 4.152F, 4.483F, 4.838F, 5.242F, 5.727F,
    // Aluminium
    4.3957F, 5.0008F, 5.3676F, 5.7781F, 6.2418F, 6.7839F, 7.4052F, 7.7354F,
    8.0601F, 8.3565F, 8.4914F, 8.3866F,
    // Gold
    1.895F, 1.933F, 1.952F, 1.958F, 1.948F, 1.914F, 1.849F, 1.833F,
    2.081F, 2.455F, 2.863F, 3.272F, 3.697F, 4.103F, 4.542F, 5.083F,
    // Copper
    1.975F, 2.045F, 2.116F, 2.207F, 2.305F, 2.397F, 2.483F, 2.564F,
    2.608F, 2.577F, 2.704F, 3.205F, 3.747F, 4.205F, 4.665F, 5.18F,
};
// clang-format on

#ifdef __cplusplus
/// Measured index of a conductor material (MaterialScattering::IndexSpectrum).
// NOLINTNEXTLINE(performance-enum-size): wire tags retain their explicit 32-bit width.
enum class ConductorSpectrum : ConductorSpectrumTag
{
    None = LUDUS_CONDUCTOR_SPECTRUM_NONE,           ///< RGB-authored: Eta and K are the material's only index.
    Silver = LUDUS_CONDUCTOR_SPECTRUM_SILVER,       ///< Johnson and Christy 1972.
    Aluminium = LUDUS_CONDUCTOR_SPECTRUM_ALUMINIUM, ///< Rakic 1995.
    Gold = LUDUS_CONDUCTOR_SPECTRUM_GOLD,           ///< Johnson and Christy 1972.
    Copper = LUDUS_CONDUCTOR_SPECTRUM_COPPER,       ///< Johnson and Christy 1972.
};
/// Highest stored ConductorSpectrum tag; readers reject larger tags.
inline constexpr ConductorSpectrum LAST_CONDUCTOR_SPECTRUM = ConductorSpectrum::Copper;
/// Report whether a raw tag names ConductorSpectrum::None or a measured spectrum.
[[nodiscard]] constexpr bool IsConductorSpectrumTagValid(ConductorSpectrumTag tag) noexcept
{
    return tag <= static_cast<ConductorSpectrumTag>(LAST_CONDUCTOR_SPECTRUM);
}
/// The lowercase name that material sources and the Editor use for `spectrum`: "none", "silver", "aluminium",
/// "gold" or "copper"; an empty view for a tag past LAST_CONDUCTOR_SPECTRUM.
[[nodiscard]] constexpr std::string_view GetConductorSpectrumName(ConductorSpectrum spectrum) noexcept
{
    switch (spectrum)
    {
        case ConductorSpectrum::None:
            return "none";
        case ConductorSpectrum::Silver:
            return "silver";
        case ConductorSpectrum::Aluminium:
            return "aluminium";
        case ConductorSpectrum::Gold:
            return "gold";
        case ConductorSpectrum::Copper:
            return "copper";
    }
    return {};
}
/// Find the spectrum whose GetConductorSpectrumName is `name`.
/// @return False, leaving outSpectrum unchanged, for any other name.
[[nodiscard]] constexpr bool TryFindConductorSpectrum(std::string_view name, ConductorSpectrum& outSpectrum) noexcept
{
    for (ConductorSpectrumTag tag = LUDUS_CONDUCTOR_SPECTRUM_NONE; IsConductorSpectrumTagValid(tag) == true; ++tag)
    {
        const ConductorSpectrum spectrum = static_cast<ConductorSpectrum>(tag);
        if (GetConductorSpectrumName(spectrum) == name)
        {
            outSpectrum = spectrum;
            return true;
        }
    }
    return false;
}
/// A complex index of refraction n + i k.
struct ConductorIndex final
{
    foundation::float32 Real = 1;       ///< n.
    foundation::float32 Extinction = 0; ///< k, nonnegative.
};
/// The measured index of `spectrum` at a vacuum wavelength: linear interpolation in wavelength between its
/// neighbouring samples, and the nearest end sample outside the table. The shader twin is
/// ComputeConductorSpectrumIndex in this header's Slang half, with the same binary32 arithmetic.
/// @param spectrum A measured spectrum; ConductorSpectrum::None returns the default index (1, 0).
/// @param wavelengthNanometers Vacuum wavelength in nanometres.
/// @return The interpolated (n, k).
[[nodiscard]] constexpr ConductorIndex ComputeConductorSpectrumIndex(ConductorSpectrum spectrum,
                                                                     foundation::float32 wavelengthNanometers) noexcept
{
    const ConductorSpectrumTag tag = static_cast<ConductorSpectrumTag>(spectrum);
    if (tag == LUDUS_CONDUCTOR_SPECTRUM_NONE || tag > LUDUS_CONDUCTOR_SPECTRUM_MEASURED_COUNT)
    {
        return {};
    }
    const ConductorSpectrumTag first = LUDUS_CONDUCTOR_SPECTRUM_FIRST_SAMPLE[tag - 1];
    const ConductorSpectrumTag last = first + LUDUS_CONDUCTOR_SPECTRUM_SAMPLES[tag - 1] - 1;
    if ((wavelengthNanometers > LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[first]) == false)
    {
        return {LUDUS_CONDUCTOR_SPECTRUM_REAL[first], LUDUS_CONDUCTOR_SPECTRUM_EXTINCTION[first]};
    }
    if (wavelengthNanometers >= LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[last])
    {
        return {LUDUS_CONDUCTOR_SPECTRUM_REAL[last], LUDUS_CONDUCTOR_SPECTRUM_EXTINCTION[last]};
    }
    ConductorSpectrumTag lower = first;
    for (ConductorSpectrumTag step = 1; step < LUDUS_CONDUCTOR_SPECTRUM_MAX_SAMPLES; ++step)
    {
        const ConductorSpectrumTag sample = first + step;
        if (sample < last && wavelengthNanometers >= LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[sample])
        {
            lower = sample;
        }
    }
    const foundation::float32 lowerWavelength = LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[lower];
    const foundation::float32 t =
        (wavelengthNanometers - lowerWavelength) / (LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[lower + 1] - lowerWavelength);
    const foundation::float32 lowerReal = LUDUS_CONDUCTOR_SPECTRUM_REAL[lower];
    const foundation::float32 lowerExtinction = LUDUS_CONDUCTOR_SPECTRUM_EXTINCTION[lower];
    return
    {
        .Real = lowerReal + (LUDUS_CONDUCTOR_SPECTRUM_REAL[lower + 1] - lowerReal) * t,
        .Extinction = lowerExtinction + (LUDUS_CONDUCTOR_SPECTRUM_EXTINCTION[lower + 1] - lowerExtinction) * t,
    };
}
} // namespace ludus::content::scene_format
#else
/// Slang spelling of ConductorSpectrum, the type of MaterialSample.IndexSpectrum. A raw tag converts only
/// explicitly: ConductorSpectrum(tag).
enum ConductorSpectrum : uint
{
    None = LUDUS_CONDUCTOR_SPECTRUM_NONE,           ///< RGB-authored: Eta and K are the material's only index.
    Silver = LUDUS_CONDUCTOR_SPECTRUM_SILVER,       ///< Johnson and Christy 1972.
    Aluminium = LUDUS_CONDUCTOR_SPECTRUM_ALUMINIUM, ///< Rakic 1995.
    Gold = LUDUS_CONDUCTOR_SPECTRUM_GOLD,           ///< Johnson and Christy 1972.
    Copper = LUDUS_CONDUCTOR_SPECTRUM_COPPER,       ///< Johnson and Christy 1972.
};
/// The measured (n, k) of `spectrum` at a vacuum wavelength in nanometres: the binary32 twin of the C++
/// ComputeConductorSpectrumIndex above. ConductorSpectrum::None returns (1, 0).
float2 ComputeConductorSpectrumIndex(ConductorSpectrum spectrum, float wavelengthNanometers)
{
    ConductorSpectrumTag tag = ConductorSpectrumTag(spectrum);
    if (tag == LUDUS_CONDUCTOR_SPECTRUM_NONE || tag > LUDUS_CONDUCTOR_SPECTRUM_MEASURED_COUNT)
        return float2(1, 0);
    ConductorSpectrumTag first = LUDUS_CONDUCTOR_SPECTRUM_FIRST_SAMPLE[tag - 1];
    ConductorSpectrumTag last = first + LUDUS_CONDUCTOR_SPECTRUM_SAMPLES[tag - 1] - 1;
    if ((wavelengthNanometers > LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[first]) == false)
        return float2(LUDUS_CONDUCTOR_SPECTRUM_REAL[first], LUDUS_CONDUCTOR_SPECTRUM_EXTINCTION[first]);
    if (wavelengthNanometers >= LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[last])
        return float2(LUDUS_CONDUCTOR_SPECTRUM_REAL[last], LUDUS_CONDUCTOR_SPECTRUM_EXTINCTION[last]);
    ConductorSpectrumTag lower = first;
    for (ConductorSpectrumTag step = 1; step < LUDUS_CONDUCTOR_SPECTRUM_MAX_SAMPLES; ++step)
    {
        ConductorSpectrumTag sample = first + step;
        if (sample < last && wavelengthNanometers >= LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[sample])
            lower = sample;
    }
    float lowerWavelength = LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[lower];
    float t =
        (wavelengthNanometers - lowerWavelength) / (LUDUS_CONDUCTOR_SPECTRUM_WAVELENGTH[lower + 1] - lowerWavelength);
    float lowerReal = LUDUS_CONDUCTOR_SPECTRUM_REAL[lower];
    float lowerExtinction = LUDUS_CONDUCTOR_SPECTRUM_EXTINCTION[lower];
    return float2(lowerReal + (LUDUS_CONDUCTOR_SPECTRUM_REAL[lower + 1] - lowerReal) * t,
                  lowerExtinction + (LUDUS_CONDUCTOR_SPECTRUM_EXTINCTION[lower + 1] - lowerExtinction) * t);
}
/// The complex index (n, k) a rough conductor's polarimetric Fresnel term uses: `spectrum`'s measured index at a
/// positive vacuum wavelength in nanometres, otherwise the declared RGB fallback, the channel means of `eta` and `k`,
/// which RGB transport, wavelength-free paths and ConductorSpectrum::None take.
float2 SelectConductorSpectrumIndex(ConductorSpectrum spectrum, float wavelengthNanometers, float3 eta, float3 k)
{
    if (spectrum == ConductorSpectrum::None || (wavelengthNanometers > 0) == false)
    {
        // The weights of scene_shader's SCENE_CHANNEL_MEAN_WEIGHT, so RGB-authored indices keep their bits.
        float3 weight = float3(1 / LUDUS_CONDUCTOR_SPECTRUM_RGB_CHANNELS);
        return float2(dot(eta, weight), dot(k, weight));
    }
    return ComputeConductorSpectrumIndex(spectrum, wavelengthNanometers);
}
#endif // __cplusplus
