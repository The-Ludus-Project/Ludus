// Polarimetric wave tracing helpers (src/wave_polarization.cpp) against analytic polarizer and Fresnel references
// evaluated independently in binary64. render-graph-authoring.md, "Polarimetric wave tracing", declares the
// representation: a camera path carries the adjoint Stokes covector of its measurement. The Rayleigh phase matrix of
// volume events is checked against the analytic degree of polarization of single scattering and against the induced
// dipole of wave_rayleigh_reference.h.
#include "../src/internal/wave_polarization.h"
#include "wave_rayleigh_reference.h"
#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace internal = ludus::graphics::renderer::internal;

constexpr float64 RADIANS_PER_DEGREE = math::kPi / 180;
constexpr float32 MEASUREMENT_TOLERANCE = 2e-6F;
constexpr float64 FRESNEL_TOLERANCE = 2e-5;
constexpr float64 PHASE_TOLERANCE_RADIANS = 1e-4;
constexpr float64 GLASS_INDEX = 1.5;
constexpr float32 GLASS_ETA = static_cast<float32>(GLASS_INDEX);

float64 Widen(float32 value) noexcept
{
    return static_cast<float64>(value);
}
/// A binary64 complex number for the independent Fresnel references.
struct Complex64 final
{
    float64 Real = 0;
    float64 Imaginary = 0;
};
Complex64 Multiply(Complex64 first, Complex64 second) noexcept
{
    return {first.Real * second.Real - first.Imaginary * second.Imaginary,
            first.Real * second.Imaginary + first.Imaginary * second.Real};
}
Complex64 Divide(Complex64 numerator, Complex64 denominator) noexcept
{
    const float64 squared = denominator.Real * denominator.Real + denominator.Imaginary * denominator.Imaginary;
    const Complex64 product = Multiply(numerator, {denominator.Real, -denominator.Imaginary});
    return {product.Real / squared, product.Imaginary / squared};
}
float64 GetSquaredMagnitude(Complex64 value) noexcept
{
    return value.Real * value.Real + value.Imaginary * value.Imaginary;
}
/// The square root whose real part is nonnegative, from the polar form.
Complex64 ComputeSquareRoot(Complex64 value) noexcept
{
    const float64 magnitude = math::Sqrt(math::Sqrt(GetSquaredMagnitude(value)));
    const float64 angle = math::Atan2(value.Imaginary, value.Real) / 2;
    return {magnitude * math::Cos(angle), magnitude * math::Sin(angle)};
}
/// The textbook amplitude reflection coefficients r_s and r_p for light from vacuum onto index n + i kappa.
void ComputeReferenceFresnel(float64 incidentRadians,
                             Complex64 eta,
                             // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): r_s then r_p, as in Fresnel.
                             Complex64& outPerpendicular,
                             Complex64& outParallel)
{
    const float64 cosine = math::Cos(incidentRadians);
    const float64 sine = math::Sin(incidentRadians);
    const Complex64 etaSquared = Multiply(eta, eta);
    // eta cos_t = sqrt(eta^2 - sin^2).
    const Complex64 etaTransmittedCosine = ComputeSquareRoot({etaSquared.Real - sine * sine, etaSquared.Imaginary});
    outPerpendicular = Divide({cosine - etaTransmittedCosine.Real, -etaTransmittedCosine.Imaginary},
                              {cosine + etaTransmittedCosine.Real, etaTransmittedCosine.Imaginary});
    // r_p = (eta^2 cos_i - eta cos_t) / (eta^2 cos_i + eta cos_t).
    const Complex64 etaSquaredCosine{etaSquared.Real * cosine, etaSquared.Imaginary * cosine};
    outParallel = Divide({etaSquaredCosine.Real - etaTransmittedCosine.Real,
                          etaSquaredCosine.Imaginary - etaTransmittedCosine.Imaginary},
                         {etaSquaredCosine.Real + etaTransmittedCosine.Real,
                          etaSquaredCosine.Imaginary + etaTransmittedCosine.Imaginary});
}
float64 WrapPhase(float64 radians) noexcept
{
    return math::Atan2(math::Sin(radians), math::Cos(radians));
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
    // A polarizer along the propagation passes nothing.
    const internal::WavePolarization sensor = internal::MakeWaveSensorPolarization(propagationWorld, {1, 0, 0}, false);
    CHECK(internal::MeasureWaveLinearPolarizer(sensor, propagationWorld) == 0);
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
    const math::Vector2 copper{0.27F, 3.41F};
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
    // The scalar throughput carries each event's unpolarized value, so an unpolarized sensor reads one after any single
    // event, polarizing or not, and an ideal depolarizer forgets an analyzer.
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
    // The same analyzer expressed in a frame turned by phi, through the same two events, measures the same polarized
    // light: the rotation into each event's s/p frame is consistent.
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
    // At normal incidence the plane of incidence is undefined: the sensor looks straight at the mirror, so the incident
    // direction, the normal and the propagation are parallel and the event falls back to the frame's own y axis. A
    // mirror keeps linear polarization, so crossed polarizers still extinguish the light.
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
        CHECK(math::Abs(parallel - cosineSquared / (1 + cosineSquared)) <= MEASUREMENT_TOLERANCE);
        CHECK(math::Abs(perpendicular - 1 / (1 + cosineSquared)) <= MEASUREMENT_TOLERANCE);
        // Rayleigh scattering of natural light is linearly polarized along the s or p axis: S2 = 0.
        CHECK(math::Abs(diagonal - 0.5) <= MEASUREMENT_TOLERANCE);
        // The unpolarized sensor reads one: the scalar throughput carries the phase function.
        CHECK(math::Abs(measure({0, 1, 0}, false) - 1) <= MEASUREMENT_TOLERANCE);
        const float64 degreeOfPolarization = (perpendicular - parallel) / (perpendicular + parallel);
        CHECK(math::Abs(degreeOfPolarization - sine * sine / (1 + cosineSquared)) <= 2 * MEASUREMENT_TOLERANCE);
        const float32 phase = internal::EvaluateWavePhase(WavePhaseModel::Rayleigh, static_cast<float32>(cosine));
        CHECK(math::Abs(Widen(phase) - RAYLEIGH_PHASE_SCALE * (1 + cosineSquared)) <=
              MEASUREMENT_TOLERANCE * RAYLEIGH_PHASE_SCALE);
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
        CHECK(math::Abs(actual.Unpolarized - expected.Unpolarized) <= 2 * MEASUREMENT_TOLERANCE);
        CHECK(math::Abs(actual.LightPolarizer - expected.LightPolarizer) <= 2 * MEASUREMENT_TOLERANCE);
        CHECK(math::Abs(actual.Analyzer - expected.Analyzer) <= 2 * MEASUREMENT_TOLERANCE);
        CHECK(math::Abs(actual.Both - expected.Both) <= 2 * MEASUREMENT_TOLERANCE);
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
                  4 * MEASUREMENT_TOLERANCE);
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
