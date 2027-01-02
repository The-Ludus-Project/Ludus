// Circular and elliptical polarization in polarimetric wave tracing (issue #2957; src/wave_polarization.cpp) against
// analytic references evaluated independently in binary64 from Jones vectors. polarimetric-wave-tracing.md, "Circular
// and elliptical polarization", declares the handedness: S3 = 2 Im(E_x conj(E_y)) for the field E e^{i(kz - wt)}, so S3
// > 0 is right-handed light, whose field turns clockwise as seen by an observer looking toward the source.
#include "../src/internal/wave_polarization.h"
#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <limits>

namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace internal = ludus::graphics::renderer::internal;

constexpr float64 RADIANS_PER_DEGREE = math::kPi / 180;
constexpr float32 QUARTER_TURN = static_cast<float32>(math::kPi / 4);
constexpr float32 MEASUREMENT_TOLERANCE = 2e-6F;
constexpr float64 STOKES_TOLERANCE = 2e-6;
constexpr float32 GLASS_ETA = 1.5F;
constexpr math::Vector2 COPPER_ETA{0.27F, 3.41F};

float64 Widen(float32 value) noexcept
{
    return static_cast<float64>(value);
}
/// A binary64 complex number for the independent Jones references.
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
Complex64 Conjugate(Complex64 value) noexcept
{
    return {value.Real, -value.Imaginary};
}
Complex64 MakePhase(float64 radians) noexcept
{
    return {math::Cos(radians), math::Sin(radians)};
}
/// A Jones vector (E_x, E_y) of the field E e^{i(kz - wt)} in a frame (x, y, propagation).
struct Jones64 final
{
    Complex64 X;
    Complex64 Y;
};
/// The Stokes vector of the declared convention: S3 = 2 Im(E_x conj(E_y)).
math::Vector4 ComputeJonesStokes(Jones64 field) noexcept
{
    const float64 xSquared = field.X.Real * field.X.Real + field.X.Imaginary * field.X.Imaginary;
    const float64 ySquared = field.Y.Real * field.Y.Real + field.Y.Imaginary * field.Y.Imaginary;
    const Complex64 cross = Multiply(field.X, Conjugate(field.Y));
    return {static_cast<float32>(xSquared + ySquared),
            static_cast<float32>(xSquared - ySquared),
            static_cast<float32>(2 * cross.Real),
            static_cast<float32>(2 * cross.Imaginary)};
}
/// The real field Re(J e^{-i w t}) at phase w t = `phase`, in the frame's (x, y).
void EvaluateJonesField(Jones64 field, float64 phase, float64& outX, float64& outY) noexcept
{
    const Complex64 time = MakePhase(-phase);
    outX = Multiply(field.X, time).Real;
    outY = Multiply(field.Y, time).Real;
}
/// The unit Stokes direction (cos 2chi cos 2psi, cos 2chi sin 2psi, sin 2chi) of the ellipse with orientation psi and
/// ellipticity chi, in binary64.
math::Vector3d MakeStokesDirection(float64 orientation, float64 ellipticity) noexcept
{
    return {math::Cos(2 * ellipticity) * math::Cos(2 * orientation),
            math::Cos(2 * ellipticity) * math::Sin(2 * orientation),
            math::Sin(2 * ellipticity)};
}
/// The Jones vector of the ellipse along x with ellipticity chi, (cos chi, -i sin chi), turned by psi from x toward y.
Jones64 MakeEllipseJones(float64 orientation, float64 ellipticity) noexcept
{
    const float64 major = math::Cos(ellipticity);
    const float64 minor = math::Sin(ellipticity);
    return {{major * math::Cos(orientation), minor * math::Sin(orientation)},
            {major * math::Sin(orientation), -minor * math::Cos(orientation)}};
}
void CheckStokes(math::Vector4 actual, math::Vector4 expected) noexcept
{
    CAPTURE(actual.X, actual.Y, actual.Z, actual.W, expected.X, expected.Y, expected.Z, expected.W);
    CHECK(math::Abs(Widen(actual.X) - Widen(expected.X)) <= STOKES_TOLERANCE);
    CHECK(math::Abs(Widen(actual.Y) - Widen(expected.Y)) <= STOKES_TOLERANCE);
    CHECK(math::Abs(Widen(actual.Z) - Widen(expected.Z)) <= STOKES_TOLERANCE);
    CHECK(math::Abs(Widen(actual.W) - Widen(expected.W)) <= STOKES_TOLERANCE);
}
math::Vector3 MakeDirection(float64 x, float64 y, float64 z) noexcept
{
    const float64 length = math::Sqrt(x * x + y * y + z * z);
    return {static_cast<float32>(x / length), static_cast<float32>(y / length), static_cast<float32>(z / length)};
}
math::Vector3 MakePlanarAxis(float64 radians) noexcept
{
    return {static_cast<float32>(math::Cos(radians)), static_cast<float32>(math::Sin(radians)), 0};
}
} // namespace

TEST_CASE("Right-handed light has S3 > 0 and turns clockwise toward the source", "[renderer][wave-polarization]")
{
    // Right-circular (1, -i) / sqrt(2): seen by an observer who looks toward the source (along -z, with x to the right
    // and y up), the field turns clockwise, so E(t) x E(t + dt) points along -z.
    const float64 inverseRoot = 1 / math::Sqrt(2.0);
    const Jones64 right{{inverseRoot, 0}, {0, -inverseRoot}};
    constexpr float64 PHASE_STEP = 0.01;
    float64 startX = 0;
    float64 startY = 0;
    float64 laterX = 0;
    float64 laterY = 0;
    EvaluateJonesField(right, 0, startX, startY);
    EvaluateJonesField(right, PHASE_STEP, laterX, laterY);
    CHECK(startX * laterY - startY * laterX < 0);
    CheckStokes(ComputeJonesStokes(right), {1, 0, 0, 1});
    CheckStokes(internal::MakeWaveEllipticalStokes(QUARTER_TURN), {1, 0, 0, 1});
    CheckStokes(internal::MakeWaveEllipticalStokes(-QUARTER_TURN), {1, 0, 0, -1});
    // An ellipse along x of ellipticity chi: (cos chi, -i sin chi), right-handed for chi > 0.
    constexpr int32 STEP_DEGREES = 15;
    constexpr int32 MAXIMUM_DEGREES = 45;
    for (int32 degrees = -MAXIMUM_DEGREES; degrees <= MAXIMUM_DEGREES; degrees += STEP_DEGREES)
    {
        CAPTURE(degrees);
        const float64 chi = degrees * RADIANS_PER_DEGREE;
        CheckStokes(internal::MakeWaveEllipticalStokes(static_cast<float32>(chi)),
                    ComputeJonesStokes(MakeEllipseJones(0, chi)));
    }
}

TEST_CASE("The Fresnel Mueller matrix uses the declared handedness", "[renderer][wave-polarization]")
{
    // The conductor's Jones matrix diag(r_p, r_s) (x = p, y = s) applied to elliptical light gives the Stokes vector
    // that the normalized Mueller matrix (1, b, c, d) gives up to its m00: the sign of d ties S3 to the e^{i(kz - wt)}
    // convention of the Fresnel coefficients.
    constexpr float32 COSINES[]{1.0F, 0.7F, 0.3F};
    for (const float32 cosine : COSINES)
    {
        CAPTURE(cosine);
        math::Vector2 perpendicular;
        math::Vector2 parallel;
        internal::ComputeWaveFresnelCoefficients(cosine, COPPER_ETA, perpendicular, parallel);
        const math::Vector4 mueller = internal::MakeWaveConductorMueller(cosine, COPPER_ETA);
        constexpr float64 ORIENTATION_DEGREES = 35;
        constexpr float64 ELLIPTICITY_DEGREES = 20;
        const Jones64 incident =
            MakeEllipseJones(ORIENTATION_DEGREES * RADIANS_PER_DEGREE, ELLIPTICITY_DEGREES * RADIANS_PER_DEGREE);
        const Jones64 reflected{Multiply({Widen(parallel.X), Widen(parallel.Y)}, incident.X),
                                Multiply({Widen(perpendicular.X), Widen(perpendicular.Y)}, incident.Y)};
        const math::Vector4 stokes = ComputeJonesStokes(incident);
        const math::Vector4 expected = ComputeJonesStokes(reflected);
        const float32 m00 = 0.5F * (math::Dot(parallel, parallel) + math::Dot(perpendicular, perpendicular));
        const math::Vector4 actual = math::Vector4{stokes.X + mueller.Y * stokes.Y,
                                                   mueller.Y * stokes.X + stokes.Y,
                                                   mueller.Z * stokes.Z + mueller.W * stokes.W,
                                                   -mueller.W * stokes.Z + mueller.Z * stokes.W} *
                                     m00;
        CheckStokes(actual, expected);
    }
}

TEST_CASE("A quarter-wave retarder converts linear polarization to circular", "[renderer][wave-polarization]")
{
    // The retarder delays E_y by a quarter wave: Jones diag(1, i). Its Mueller matrix matches the Jones reference for
    // linear, circular and elliptical light, turns linear light at +-45 degrees from its fast axis into left- and
    // right-circular light, and turns circular light back into linear light.
    const Complex64 delay{0, 1};
    constexpr int32 STEP_DEGREES = 30;
    constexpr int32 HALF_TURN_DEGREES = 180;
    constexpr float64 ELLIPTICITY_OFFSET_DEGREES = 45;
    for (int32 degrees = 0; degrees < HALF_TURN_DEGREES; degrees += STEP_DEGREES)
    {
        CAPTURE(degrees);
        const float64 chi = (static_cast<float64>(degrees) - ELLIPTICITY_OFFSET_DEGREES) * RADIANS_PER_DEGREE / 2;
        const float64 psi = degrees * RADIANS_PER_DEGREE;
        const Jones64 incident = MakeEllipseJones(psi, chi);
        const Jones64 retarded{incident.X, Multiply(delay, incident.Y)};
        CheckStokes(internal::ApplyWaveQuarterWaveRetarder(ComputeJonesStokes(incident)), ComputeJonesStokes(retarded));
    }
    CheckStokes(internal::ApplyWaveQuarterWaveRetarder({1, 0, 1, 0}), {1, 0, 0, -1});
    CheckStokes(internal::ApplyWaveQuarterWaveRetarder({1, 0, -1, 0}), {1, 0, 0, 1});
    CheckStokes(internal::ApplyWaveQuarterWaveRetarder({1, 0, 0, 1}), {1, 0, 1, 0});
    // A retarder whose fast axis is at theta: express the light in the fast-axis frame, retard and turn back. Linear
    // light at theta - 45 degrees leaves right-circular, whatever theta.
    constexpr int32 AXIS_STEP_DEGREES = 25;
    for (int32 degrees = 0; degrees < HALF_TURN_DEGREES; degrees += AXIS_STEP_DEGREES)
    {
        CAPTURE(degrees);
        const float64 theta = degrees * RADIANS_PER_DEGREE;
        const float64 linear = theta - math::kPi / 4;
        const math::Vector4 incident{1,
                                     static_cast<float32>(math::Cos(2 * linear)),
                                     static_cast<float32>(math::Sin(2 * linear)),
                                     0};
        const math::Vector2 fastAxis{static_cast<float32>(math::Cos(theta)), static_cast<float32>(math::Sin(theta))};
        const math::Vector4 retarded =
            internal::ApplyWaveQuarterWaveRetarder(internal::RotateWaveStokesToAxis(incident, fastAxis));
        CheckStokes(internal::RotateWaveStokesToAxis(retarded, {fastAxis.X, -fastAxis.Y}), {1, 0, 0, 1});
    }
    // The covector form is the transposed matrix: c . (M S) = (M^T c) . S.
    const math::Vector4 covector{0.3F, -0.2F, 0.7F, 0.4F};
    const math::Vector4 stokes{1, 0.1F, -0.5F, 0.6F};
    CHECK(math::Abs(math::Dot(covector, internal::ApplyWaveQuarterWaveRetarder(stokes)) -
                    math::Dot(internal::ApplyWaveQuarterWaveRetarderToCovector(covector), stokes)) <=
          MEASUREMENT_TOLERANCE);
}

TEST_CASE("An elliptical analyzer is a quarter-wave retarder followed by a linear polarizer",
          "[renderer][wave-polarization]")
{
    // The analyzer of ellipticity chi measures (1/2) (1, cos 2chi, sin 2chi, 0) . (Q S): a linear polarizer at chi
    // behind the retarder Q whose fast axis is the analyzer axis. It passes MakeWaveEllipticalStokes(chi) fully.
    const math::Vector3 propagationWorld{0, 0, 1};
    const math::Vector3 axisWorld{1, 0, 0};
    const math::Vector4 stokes{1, 0.2F, -0.4F, 0.5F};
    constexpr int32 STEP_DEGREES = 15;
    constexpr int32 MAXIMUM_DEGREES = 45;
    for (int32 degrees = -MAXIMUM_DEGREES; degrees <= MAXIMUM_DEGREES; degrees += STEP_DEGREES)
    {
        CAPTURE(degrees);
        const float32 chi = static_cast<float32>(degrees * RADIANS_PER_DEGREE);
        const internal::WavePolarization analyzer =
            internal::MakeWaveEllipticalSensorPolarization(propagationWorld, axisWorld, chi);
        const math::Vector4 linearAnalyzer{0.5F, 0.5F * math::Cos(2 * chi), 0.5F * math::Sin(2 * chi), 0};
        CHECK(math::Abs(math::Dot(analyzer.Covector, stokes) -
                        math::Dot(linearAnalyzer, internal::ApplyWaveQuarterWaveRetarder(stokes))) <=
              MEASUREMENT_TOLERANCE);
        CHECK(math::Abs(math::Dot(analyzer.Covector, internal::MakeWaveEllipticalStokes(chi)) - 1) <=
              MEASUREMENT_TOLERANCE);
    }
    // Zero ellipticity is the linear analyzer.
    const internal::WavePolarization linear =
        internal::MakeWaveSensorPolarization(propagationWorld, MakeDirection(1, 1, 0), true);
    const internal::WavePolarization elliptical =
        internal::MakeWaveEllipticalSensorPolarization(propagationWorld, MakeDirection(1, 1, 0), 0);
    CHECK(math::Abs(math::Dot(linear.Covector - elliptical.Covector, linear.Covector - elliptical.Covector)) == 0);
}

TEST_CASE("A circular analyzer extinguishes the opposite handedness", "[renderer][wave-polarization]")
{
    // Unpolarized light passes an elliptical polarizer (psi_s, chi_s), travels along +z and meets an elliptical
    // analyzer (psi_a, chi_a): it measures (1/4) (1 + u_a . u_s) of the Stokes directions u. Circular analyzers pass
    // half of circular light of their handedness and none of the opposite, whatever either axis.
    const math::Vector3 propagationWorld{0, 0, 1};
    constexpr int32 AXIS_STEP_DEGREES = 40;
    constexpr int32 HALF_TURN_DEGREES = 180;
    for (int32 analyzerDegrees = 0; analyzerDegrees < HALF_TURN_DEGREES; analyzerDegrees += AXIS_STEP_DEGREES)
    {
        for (int32 sourceDegrees = 0; sourceDegrees < HALF_TURN_DEGREES; sourceDegrees += AXIS_STEP_DEGREES)
        {
            CAPTURE(analyzerDegrees, sourceDegrees);
            const math::Vector3 analyzerAxisWorld = MakePlanarAxis(analyzerDegrees * RADIANS_PER_DEGREE);
            const math::Vector3 sourceAxisWorld = MakePlanarAxis(sourceDegrees * RADIANS_PER_DEGREE);
            const internal::WavePolarization right =
                internal::MakeWaveEllipticalSensorPolarization(propagationWorld, analyzerAxisWorld, QUARTER_TURN);
            const internal::WavePolarization left =
                internal::MakeWaveEllipticalSensorPolarization(propagationWorld, analyzerAxisWorld, -QUARTER_TURN);
            CHECK(math::Abs(internal::MeasureWaveEllipticalPolarizer(right, sourceAxisWorld, QUARTER_TURN) - 0.5F) <=
                  MEASUREMENT_TOLERANCE);
            CHECK(internal::MeasureWaveEllipticalPolarizer(right, sourceAxisWorld, -QUARTER_TURN) <=
                  MEASUREMENT_TOLERANCE);
            CHECK(internal::MeasureWaveEllipticalPolarizer(left, sourceAxisWorld, QUARTER_TURN) <=
                  MEASUREMENT_TOLERANCE);
            CHECK(math::Abs(internal::MeasureWaveEllipticalPolarizer(left, sourceAxisWorld, -QUARTER_TURN) - 0.5F) <=
                  MEASUREMENT_TOLERANCE);
            // A circular analyzer reads half of any linear light, and a linear analyzer half of circular light.
            CHECK(math::Abs(internal::MeasureWaveEllipticalPolarizer(right, sourceAxisWorld, 0) - 0.25F) <=
                  MEASUREMENT_TOLERANCE);
            CHECK(math::Abs(internal::MeasureWaveLinearPolarizer(right, sourceAxisWorld) - 0.25F) <=
                  MEASUREMENT_TOLERANCE);
            // General elliptical states against the binary64 reference.
            constexpr int32 ELLIPTICITY_STEP_DEGREES = 15;
            constexpr int32 MAXIMUM_DEGREES = 45;
            for (int32 chiDegrees = -MAXIMUM_DEGREES; chiDegrees <= MAXIMUM_DEGREES;
                 chiDegrees += ELLIPTICITY_STEP_DEGREES)
            {
                CAPTURE(chiDegrees);
                const float64 analyzerChi = chiDegrees * RADIANS_PER_DEGREE;
                const float64 sourceChi = (MAXIMUM_DEGREES - chiDegrees) * RADIANS_PER_DEGREE / 2;
                const internal::WavePolarization analyzer =
                    internal::MakeWaveEllipticalSensorPolarization(propagationWorld,
                                                                   analyzerAxisWorld,
                                                                   static_cast<float32>(analyzerChi));
                const float64 expected =
                    0.25 * (1 + math::Dot(MakeStokesDirection(analyzerDegrees * RADIANS_PER_DEGREE, analyzerChi),
                                          MakeStokesDirection(sourceDegrees * RADIANS_PER_DEGREE, sourceChi)));
                CHECK(math::Abs(Widen(internal::MeasureWaveEllipticalPolarizer(analyzer,
                                                                               sourceAxisWorld,
                                                                               static_cast<float32>(sourceChi))) -
                                expected) <= Widen(MEASUREMENT_TOLERANCE));
                // The orthogonal state (psi + 90 degrees, -chi) is extinguished.
                const math::Vector3 orthogonalAxisWorld =
                    MakePlanarAxis((analyzerDegrees * RADIANS_PER_DEGREE) + (math::kPi / 2));
                CHECK(internal::MeasureWaveEllipticalPolarizer(analyzer,
                                                               orthogonalAxisWorld,
                                                               static_cast<float32>(-analyzerChi)) <=
                      MEASUREMENT_TOLERANCE);
            }
        }
    }
}

TEST_CASE("Reflection at normal incidence flips circular handedness", "[renderer][wave-polarization]")
{
    // A right-circular analyzer looks along -z at a mirror whose normal is +z, lit by a circular polarizer along the
    // same axis. A mirror at normal incidence reverses the handedness: the analyzer reads right-circular light as
    // left-circular, so it passes half of the left-circular light and none of the right-circular light. A slightly
    // oblique view keeps the result within the Fresnel equations' small departure from normal incidence.
    const math::Vector3 normalWorld{0, 0, 1};
    const math::Vector4 mirrors[]{internal::MakeWaveConductorMueller(1, COPPER_ETA),
                                  internal::MakeWaveDielectricMueller(1, GLASS_ETA, false, false, true)};
    constexpr float64 OBLIQUE_DEGREES = 1;
    constexpr float32 OBLIQUE_TOLERANCE = 1e-4F;
    const math::Vector3 axesWorld[]{{1, 0, 0}, MakeDirection(1, 2, 0)};
    for (const math::Vector4& mirror : mirrors)
    {
        for (const math::Vector3& analyzerAxisWorld : axesWorld)
        {
            internal::WavePolarization state =
                internal::MakeWaveEllipticalSensorPolarization(normalWorld, analyzerAxisWorld, QUARTER_TURN);
            internal::ScatterWavePolarization(state, -normalWorld, normalWorld, mirror, 1);
            CHECK(math::Abs(math::Length(state.AxisWorld) - 1) <= MEASUREMENT_TOLERANCE);
            CHECK(internal::MeasureWaveEllipticalPolarizer(state, {1, 0, 0}, QUARTER_TURN) <= MEASUREMENT_TOLERANCE);
            CHECK(math::Abs(internal::MeasureWaveEllipticalPolarizer(state, {1, 0, 0}, -QUARTER_TURN) - 0.5F) <=
                  MEASUREMENT_TOLERANCE);
        }
        const float64 angle = OBLIQUE_DEGREES * RADIANS_PER_DEGREE;
        const math::Vector3 outgoingWorld = MakeDirection(math::Sin(angle), 0, math::Cos(angle));
        const math::Vector3 incidentWorld = MakeDirection(math::Sin(angle), 0, -math::Cos(angle));
        internal::WavePolarization oblique =
            internal::MakeWaveEllipticalSensorPolarization(outgoingWorld, {0, 1, 0}, QUARTER_TURN);
        internal::ScatterWavePolarization(oblique, incidentWorld, normalWorld, mirror, 1);
        CHECK(internal::MeasureWaveEllipticalPolarizer(oblique, {0, 1, 0}, QUARTER_TURN) <= OBLIQUE_TOLERANCE);
        CHECK(math::Abs(internal::MeasureWaveEllipticalPolarizer(oblique, {0, 1, 0}, -QUARTER_TURN) - 0.5F) <=
              OBLIQUE_TOLERANCE);
    }
}

TEST_CASE("Elliptical measurements do not depend on the frame", "[renderer][wave-polarization]")
{
    // Frame-rotation invariance: the same elliptical analyzer expressed in a frame turned by phi, through the same two
    // events, measures the same elliptical light; and turning the analyzer and the source polarizer together about
    // the propagation leaves their measurement unchanged.
    const math::Vector3 outgoingWorld = MakeDirection(0.1, 0.2, 1);
    const math::Vector3 firstIncidentWorld = MakeDirection(0.7, -0.2, -0.6);
    const math::Vector3 firstNormalWorld = MakeDirection(-0.3, 0.1, 1);
    const math::Vector3 secondIncidentWorld = MakeDirection(-0.4, 0.8, 0.3);
    const math::Vector3 secondNormalWorld = MakeDirection(-0.6, 0.2, -0.5);
    const math::Vector3 lightAxisWorld = MakeDirection(0.3, 1, -0.2);
    constexpr float32 ANALYZER_ELLIPTICITY = 0.3F;
    constexpr float32 LIGHT_ELLIPTICITY = -0.55F;
    const math::Vector4 first = internal::MakeWaveConductorMueller(0.5F, COPPER_ETA);
    const math::Vector4 second = internal::MakeWaveDielectricMueller(0.6F, GLASS_ETA, false, false, true);
    const auto measure = [&](internal::WavePolarization state) {
        internal::ScatterWavePolarization(state, firstIncidentWorld, firstNormalWorld, first, 1);
        internal::ScatterWavePolarization(state, secondIncidentWorld, secondNormalWorld, second, 0.75F);
        return internal::MeasureWaveEllipticalPolarizer(state, lightAxisWorld, LIGHT_ELLIPTICITY);
    };
    const internal::WavePolarization analyzer =
        internal::MakeWaveEllipticalSensorPolarization(outgoingWorld, MakeDirection(1, -0.4, 0), ANALYZER_ELLIPTICITY);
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
        // The analyzer and the light polarizer turned together by phi about +z.
        const math::Vector3 propagationWorld{0, 0, 1};
        const float64 analyzerAngle = 0.4;
        const float64 sourceAngle = 1.1;
        const internal::WavePolarization unturned =
            internal::MakeWaveEllipticalSensorPolarization(propagationWorld,
                                                           MakePlanarAxis(analyzerAngle),
                                                           ANALYZER_ELLIPTICITY);
        const internal::WavePolarization rotated =
            internal::MakeWaveEllipticalSensorPolarization(propagationWorld,
                                                           MakePlanarAxis(analyzerAngle + phi),
                                                           ANALYZER_ELLIPTICITY);
        CHECK(math::Abs(
                  internal::MeasureWaveEllipticalPolarizer(rotated,
                                                           MakePlanarAxis(sourceAngle + phi),
                                                           LIGHT_ELLIPTICITY) -
                  internal::MeasureWaveEllipticalPolarizer(unturned, MakePlanarAxis(sourceAngle), LIGHT_ELLIPTICITY)) <=
              MEASUREMENT_TOLERANCE);
        // A circular analyzer's axis is immaterial.
        const internal::WavePolarization circular =
            internal::MakeWaveEllipticalSensorPolarization(propagationWorld, MakePlanarAxis(phi), QUARTER_TURN);
        CHECK(math::Abs(internal::MeasureWaveEllipticalPolarizer(circular, {1, 0, 0}, LIGHT_ELLIPTICITY) -
                        static_cast<float32>(0.25 * (1 + math::Sin(2 * Widen(LIGHT_ELLIPTICITY))))) <=
              MEASUREMENT_TOLERANCE);
    }
}

TEST_CASE("Ellipticity angles outside a quarter turn are invalid", "[renderer][wave-polarization]")
{
    CHECK(internal::IsWaveEllipticityValid(0) == true);
    CHECK(internal::IsWaveEllipticityValid(QUARTER_TURN) == true);
    CHECK(internal::IsWaveEllipticityValid(-QUARTER_TURN) == true);
    CHECK(internal::IsWaveEllipticityValid(QUARTER_TURN * 1.001F) == false);
    CHECK(internal::IsWaveEllipticityValid(std::numeric_limits<float32>::quiet_NaN()) == false);
}
