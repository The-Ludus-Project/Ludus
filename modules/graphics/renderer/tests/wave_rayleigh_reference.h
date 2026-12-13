#pragma once
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

// An independent binary64 reference for the Rayleigh phase matrix of polarimetric wave tracing
// (WavePhaseModel::Rayleigh in src/internal/wave_polarization.h and wave_polarization.slang), shared by the CPU tests
// (wave_polarization_tests.cpp) and the GPU parity test (wave_polarization_parity_tests.cpp).
//
// It does not use Stokes parameters or Mueller matrices. A small, optically isotropic sphere in a field of unit
// polarization e (across the incident propagation i) radiates as an induced dipole p ~ e: the far field scattered
// along o is the projection of e across o, so light leaving through an ideal analyzer a (across o) has intensity
// ~ (a . e)^2, and an unpolarized sensor reads ~ 1 - (e . o)^2. Natural light averages e over the plane across i,
// which gives ~ (1 + cos^2 theta) / 2 at the sensor. The transport normalizes every phase matrix so that natural light
// read by an unpolarized sensor measures one, so each reading below is divided by (1 + cos^2 theta) / 2 per event.
// Thanks to John David Jackson, "Classical Electrodynamics", 3rd edition (Wiley, 1999), Section 10.1, for the
// scattering of polarized light by small dielectric spheres in the dipole approximation.
namespace ludus::graphics::renderer::testing
{
/// One single-scattering geometry: light travels along IncidentWorld, scatters, and travels along ScatteredWorld to
/// the camera. The light polarizer's axis is LightAxisWorld (projected across IncidentWorld) and the camera analyzer's
/// is AnalyzerAxisWorld (projected across ScatteredWorld). Every direction is a binary32 unit vector.
struct RayleighCase final
{
    foundation::math::Vector3 IncidentWorld{};
    foundation::math::Vector3 ScatteredWorld{};
    foundation::math::Vector3 LightAxisWorld{};
    foundation::math::Vector3 AnalyzerAxisWorld{};
};
/// The camera's normalized readings of one Rayleigh event for unpolarized light of unit intensity, or for the half of
/// it that passed the light polarizer, read by an unpolarized sensor or through the analyzer.
struct RayleighReadings final
{
    foundation::float64 Unpolarized = 0;
    foundation::float64 LightPolarizer = 0;
    foundation::float64 Analyzer = 0;
    foundation::float64 Both = 0;
};
/// Number of generated geometries; MakeRayleighCases appends exact forward and backward scattering to them.
inline constexpr foundation::usize RAYLEIGH_RANDOM_CASE_COUNT = 14;
inline constexpr foundation::usize RAYLEIGH_CASE_COUNT = RAYLEIGH_RANDOM_CASE_COUNT + 2;

inline foundation::math::Vector3d WidenRayleighDirection(foundation::math::Vector3 value) noexcept
{
    return {static_cast<foundation::float64>(value.X),
            static_cast<foundation::float64>(value.Y),
            static_cast<foundation::float64>(value.Z)};
}
inline foundation::math::Vector3d NormalizeRayleighDirection(foundation::math::Vector3d value) noexcept
{
    return value * (1 / foundation::math::Sqrt(foundation::math::Dot(value, value)));
}
/// axis projected across direction, normalized.
inline foundation::math::Vector3d ProjectRayleighAxis(foundation::math::Vector3d axis,
                                                      foundation::math::Vector3d direction) noexcept
{
    return NormalizeRayleighDirection(axis - direction * foundation::math::Dot(axis, direction));
}
inline foundation::math::Vector3 RoundRayleighDirection(foundation::math::Vector3d value) noexcept
{
    const foundation::math::Vector3d unit = NormalizeRayleighDirection(value);
    return {static_cast<foundation::float32>(unit.X),
            static_cast<foundation::float32>(unit.Y),
            static_cast<foundation::float32>(unit.Z)};
}
/// SplitMix64, a fixed generator for reproducible cases.
inline foundation::uint64 NextRayleighBits(foundation::uint64& inoutState) noexcept
{
    inoutState += 0x9e3779b97f4a7c15ULL;
    foundation::uint64 bits = inoutState;
    bits = (bits ^ (bits >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    bits = (bits ^ (bits >> 27U)) * 0x94d049bb133111ebULL;
    return bits ^ (bits >> 31U);
}
/// A uniform direction on the sphere.
inline foundation::math::Vector3d MakeRayleighDirection(foundation::uint64& inoutState) noexcept
{
    constexpr foundation::float64 UNIT = 1.0 / 9007199254740992.0;
    const foundation::float64 u = static_cast<foundation::float64>(NextRayleighBits(inoutState) >> 11U) * UNIT;
    const foundation::float64 v = static_cast<foundation::float64>(NextRayleighBits(inoutState) >> 11U) * UNIT;
    const foundation::float64 z = 1 - 2 * u;
    const foundation::float64 radius = foundation::math::Sqrt(foundation::math::Max(1 - z * z, 0.0));
    const foundation::float64 angle = 2 * foundation::math::kPi * v;
    return {radius * foundation::math::Cos(angle), radius * foundation::math::Sin(angle), z};
}
/// Random geometries away from the singular configurations (exact forward or backward scattering, an axis along its
/// propagation), then exact forward and backward scattering along +z with axes across it.
inline foundation::StaticArray<RayleighCase, RAYLEIGH_CASE_COUNT> MakeRayleighCases() noexcept
{
    namespace math = foundation::math;
    constexpr foundation::float64 LARGEST_SCATTERING_COSINE = 0.99;
    constexpr foundation::float64 SMALLEST_AXIS_SINE = 0.2;
    foundation::uint64 state = 0x2958;
    foundation::StaticArray<RayleighCase, RAYLEIGH_CASE_COUNT> cases{};
    foundation::usize count = 0;
    while (count < RAYLEIGH_RANDOM_CASE_COUNT)
    {
        const math::Vector3d incident = MakeRayleighDirection(state);
        const math::Vector3d scattered = MakeRayleighDirection(state);
        const math::Vector3d lightAxis = MakeRayleighDirection(state);
        const math::Vector3d analyzerAxis = MakeRayleighDirection(state);
        const foundation::float64 lightAxisCosine = math::Dot(lightAxis, incident);
        const foundation::float64 analyzerAxisCosine = math::Dot(analyzerAxis, scattered);
        if (math::Abs(math::Dot(incident, scattered)) > LARGEST_SCATTERING_COSINE ||
            1 - lightAxisCosine * lightAxisCosine < SMALLEST_AXIS_SINE * SMALLEST_AXIS_SINE ||
            1 - analyzerAxisCosine * analyzerAxisCosine < SMALLEST_AXIS_SINE * SMALLEST_AXIS_SINE)
        {
            continue;
        }
        cases[count] = {RoundRayleighDirection(incident),
                        RoundRayleighDirection(scattered),
                        RoundRayleighDirection(lightAxis),
                        RoundRayleighDirection(analyzerAxis)};
        ++count;
    }
    cases[count] = {{0, 0, 1}, {0, 0, 1}, {1, 0, 0}, RoundRayleighDirection({1, 1, 0})};
    cases[count + 1] = {{0, 0, 1}, {0, 0, -1}, {1, 0, 0}, RoundRayleighDirection({1, 1, 0})};
    return cases;
}
/// The induced dipole's normalized readings of one case, from its binary32 inputs widened to binary64.
inline RayleighReadings MeasureRayleighDipole(const RayleighCase& rayleighCase) noexcept
{
    namespace math = foundation::math;
    const math::Vector3d incident = NormalizeRayleighDirection(WidenRayleighDirection(rayleighCase.IncidentWorld));
    const math::Vector3d scattered = NormalizeRayleighDirection(WidenRayleighDirection(rayleighCase.ScatteredWorld));
    const math::Vector3d polarization =
        ProjectRayleighAxis(WidenRayleighDirection(rayleighCase.LightAxisWorld), incident);
    const math::Vector3d analyzer =
        ProjectRayleighAxis(WidenRayleighDirection(rayleighCase.AnalyzerAxisWorld), scattered);
    const foundation::float64 cosine = math::Dot(incident, scattered);
    // 1 / ((1 + cos^2) / 2): natural light read by an unpolarized sensor measures one.
    const foundation::float64 normalization = 2 / (1 + cosine * cosine);
    const foundation::float64 polarizationAlongScattered = math::Dot(polarization, scattered);
    const foundation::float64 analyzerAlongIncident = math::Dot(analyzer, incident);
    const foundation::float64 analyzerAlongPolarization = math::Dot(analyzer, polarization);
    RayleighReadings result;
    result.Unpolarized = 1;
    // Half of the light passes the polarizer.
    result.LightPolarizer = normalization * 0.5 * (1 - polarizationAlongScattered * polarizationAlongScattered);
    // The mean of (a . e)^2 over e across i is (1 - (a . i)^2) / 2.
    result.Analyzer = normalization * 0.5 * (1 - analyzerAlongIncident * analyzerAlongIncident);
    result.Both = normalization * 0.5 * analyzerAlongPolarization * analyzerAlongPolarization;
    return result;
}
} // namespace ludus::graphics::renderer::testing
