#include "../src/internal/wave_fraunhofer_diffraction.h"
#include "wave_fresnel_reference.h"
#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

// Analytic checks of the distant-source connection (render-graph-authoring.md, "Distant and environment emission"):
// a directional light above a screen at z = 0 diffracts onto receivers one metre below it. The references are
// independent of the operators. Plane-wave Fresnel-Kirchhoff diffraction uses wave_fresnel_reference.h; the declared
// Gaussian beam (waist Sigma^2 = D / k at the receiver) observed on the axis behind a thin screen gives
// U / U0 = sqrt(beta / 2pi) times the integral of exp(-beta x^2 / 2) over the open part of the screen, with
// beta = 1 / (Sigma^2 - i d / k) - i k / d at the screen's distance d from the receiver, by Simpson quadrature.
namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace internal = ludus::graphics::renderer::internal;
namespace rhi = ludus::graphics::rhi;
using ludus::graphics::renderer::WaveField;
using wave_test::EvaluateFresnelEdge;

constexpr float64 EDGE_WAVELENGTH_WORLD = 0.005;
/// The lattice resolves the beam's Fresnel zones at a longer wavelength, as in the relay checks.
constexpr float64 LATTICE_WAVELENGTH_WORLD = 0.01;
/// The light shines straight down; receivers lie this far below the z = 0 screen.
constexpr math::Vector3d TOWARD_LIGHT_WORLD{0, 0, 1};
constexpr float64 SCREEN_TO_RECEIVER_WORLD = 1;
/// Half height of the screen rectangles along y, and the far edge of each half plane.
constexpr float32 SCREEN_HALF_HEIGHT_WORLD = 2;
constexpr float32 FAR_EDGE_WORLD = 2;
/// A small triangle far above and beside the screen enlarges the scene's bounding sphere, which moves the virtual
/// source plane about 640 m away. The beam then approaches a plane wave: an edge at Fresnel number v sees the waist's
/// taper exp(-pi v^2 d / 2D), and its curvature shifts the kernel by a relative d / D, about 0.16% here.
constexpr float32 MARKER_X_WORLD = 300;
constexpr float32 MARKER_Z_WORLD = 600;
constexpr float32 MARKER_SIZE_WORLD = 1;
/// Relative power agreement of plane-wave UTD with Fresnel-Kirchhoff on the admitted knife-edge Fresnel numbers, as
/// for the point-source knife edge (deep shadow and the first lit fringes).
constexpr float64 KNIFE_EDGE_RELATIVE_TOLERANCE = 0.015;
constexpr float64 KNIFE_EDGE_MINIMUM_V = -1.2;
constexpr float64 KNIFE_EDGE_MAXIMUM_V = 3.5;
/// Slit of width 10 cm: the half-width's Fresnel number is one at the edge wavelength.
constexpr float32 SLIT_HALF_WIDTH_WORLD = 0.05F;
/// Absolute power agreement across the slit pattern, whose minima make a relative bound meaningless. Measured on an
/// Apple M5: 0.0023.
constexpr float64 SLIT_POWER_TOLERANCE = 0.005;
/// Field agreement of the Fraunhofer operator with the Gaussian-beam integral (the operator's segment error), as for
/// finite sources. Measured: 0.0017.
constexpr float64 FRAUNHOFER_FIELD_TOLERANCE = 0.003;
/// The 16 x 16 lattice's 2 x 2 coverage samples per cell quantize an edge to half a cell, about 0.27 Fresnel units on
/// this sweep, so its field departs from the beam's integral by up to about 0.24 for finite and distant sources alike.
/// The distant lattice may exceed the finite lattice's largest error on the same mode size by this margin.
constexpr float64 LATTICE_RELATIVE_MARGIN = 0.01;
/// The half plane through the axis passes a quarter of the power for any beam; the lattice keeps it to coverage
/// sampling.
constexpr float64 BOUNDARY_POWER = 0.25;
constexpr float64 BOUNDARY_TOLERANCE = 0.001;
/// Power agreement of the far-plane beam with plane-wave diffraction: the Fraunhofer segment error dominates the
/// beam's own departure from the plane wave there. Measured: 0.0038.
constexpr float64 PLANE_WAVE_POWER_TOLERANCE = 0.008;
/// Receiver sweep along x.
constexpr float64 RECEIVER_STEP_WORLD = 0.0075;
constexpr int32 RECEIVER_STEPS = 16;
/// Simpson intervals over each Gaussian reference, truncated where the envelope falls below exp(-TAIL_EXPONENT).
constexpr usize SIMPSON_INTERVALS = 40000;
constexpr float64 TAIL_EXPONENT = 30;
/// The plane-wave UTD field matches a point source at distance S to O(1 / S): about 6e-4 at 1 km, here at 10 km.
constexpr float64 RECEDED_SOURCE_WORLD = 10000;
constexpr float64 NEAR_SOURCE_WORLD = 10;
constexpr float64 RECEDED_FIELD_TOLERANCE = 1e-4;
constexpr float64 CONVERGENCE_RATIO = 300;

float64 MeasurePower(WaveField field)
{
    return field.Real * field.Real + field.Imaginary * field.Imaginary;
}
float64 MeasureDistance(WaveField first, WaveField second)
{
    return math::Sqrt(MeasurePower({first.Real - second.Real, first.Imaginary - second.Imaginary}));
}
void AddTriangle(internal::ReferenceSceneData& inoutScene,
                 math::Vector3 first,
                 math::Vector3 second,
                 math::Vector3 third)
{
    internal::ReferenceTriangle triangle;
    triangle.Positions[0] = first;
    triangle.Positions[1] = second;
    triangle.Positions[2] = third;
    triangle.Area = 1;
    triangle.GeometricNormal = {0, 0, 1};
    REQUIRE(inoutScene.Triangles.TryAdd(triangle) == true);
}
/// A screen rectangle at z = 0 between two x values.
void AddScreenRectangle(internal::ReferenceSceneData& inoutScene, float32 left, float32 right)
{
    AddTriangle(inoutScene,
                {left, -SCREEN_HALF_HEIGHT_WORLD, 0},
                {right, -SCREEN_HALF_HEIGHT_WORLD, 0},
                {right, SCREEN_HALF_HEIGHT_WORLD, 0});
    AddTriangle(inoutScene,
                {left, -SCREEN_HALF_HEIGHT_WORLD, 0},
                {right, SCREEN_HALF_HEIGHT_WORLD, 0},
                {left, SCREEN_HALF_HEIGHT_WORLD, 0});
}
enum class Screen : uint8
{
    /// The screen covers x < 0.
    KnifeEdge,
    /// The screen covers |x| > SLIT_HALF_WIDTH_WORLD.
    Slit,
};
internal::ReferenceSceneData MakeScene(Screen screen, bool hasFarMarker)
{
    internal::ReferenceSceneData scene;
    if (screen == Screen::KnifeEdge)
    {
        AddScreenRectangle(scene, -FAR_EDGE_WORLD, 0);
    }
    else
    {
        AddScreenRectangle(scene, -FAR_EDGE_WORLD, -SLIT_HALF_WIDTH_WORLD);
        AddScreenRectangle(scene, SLIT_HALF_WIDTH_WORLD, FAR_EDGE_WORLD);
    }
    if (hasFarMarker == true)
    {
        AddTriangle(scene,
                    {MARKER_X_WORLD, 0, MARKER_Z_WORLD},
                    {MARKER_X_WORLD + MARKER_SIZE_WORLD, 0, MARKER_Z_WORLD},
                    {MARKER_X_WORLD, MARKER_SIZE_WORLD, MARKER_Z_WORLD});
    }
    REQUIRE(internal::BuildReferenceBvh(scene) == rhi::RasterStatus::Ready);
    return scene;
}
enum class Operator : uint8
{
    AngularSpectrum,
    UtdEdgeDiffraction,
    FraunhoferEdgeDiffraction,
};
float64 GetWavelength(Operator connection)
{
    return connection == Operator::AngularSpectrum ? LATTICE_WAVELENGTH_WORLD : EDGE_WAVELENGTH_WORLD;
}
math::Vector3d MakeReceiver(float64 receiverX)
{
    return {receiverX, 0, -SCREEN_TO_RECEIVER_WORLD};
}
internal::WaveConnectionChain
MakeDistantChain(const internal::ReferenceSceneData& scene, float64 receiverX, Operator connection)
{
    internal::WaveConnectionChain chain;
    REQUIRE(internal::TryMakeDistantWaveConnectionChain(scene,
                                                        MakeReceiver(receiverX),
                                                        TOWARD_LIGHT_WORLD,
                                                        GetWavelength(connection),
                                                        chain) == true);
    return chain;
}
WaveField EvaluateChain(const internal::ReferenceSceneData& scene,
                        const internal::WaveConnectionChain& chain,
                        Operator connection)
{
    WaveField field{};
    rhi::RasterStatus status = rhi::RasterStatus::Failed;
    switch (connection)
    {
        case Operator::AngularSpectrum:
            status = internal::EvaluateWaveChainConnection(scene, chain, GetWavelength(connection), field);
            break;
        case Operator::UtdEdgeDiffraction:
            status = internal::EvaluateUtdChainConnection(scene, chain, GetWavelength(connection), field);
            break;
        case Operator::FraunhoferEdgeDiffraction:
            status = internal::EvaluateFraunhoferChainConnection(scene, chain, GetWavelength(connection), field);
            break;
    }
    REQUIRE(status == rhi::RasterStatus::Ready);
    return field;
}
WaveField EvaluateDistant(const internal::ReferenceSceneData& scene, float64 receiverX, Operator connection)
{
    return EvaluateChain(scene, MakeDistantChain(scene, receiverX, connection), connection);
}
/// Plane-wave Fresnel number per metre of transverse offset at the screen.
float64 ComputeFresnelScale(float64 wavelengthWorld)
{
    return math::Sqrt(2 / (wavelengthWorld * SCREEN_TO_RECEIVER_WORLD));
}
/// An open interval of transverse offsets from a receiver's axis, in metres.
struct OpenInterval final
{
    float64 LowWorld = 0;
    float64 HighWorld = 0;
};
/// Plane-wave Fresnel-Kirchhoff field through the open interval of transverse offsets from the axis.
WaveField EvaluatePlaneWaveOpening(const OpenInterval& open, float64 wavelengthWorld)
{
    const float64 scale = ComputeFresnelScale(wavelengthWorld);
    const WaveField low = EvaluateFresnelEdge(open.LowWorld * scale);
    const WaveField high = EvaluateFresnelEdge(open.HighWorld * scale);
    return {low.Real - high.Real, low.Imaginary - high.Imaginary};
}
struct ComplexValue final
{
    float64 Real = 0;
    float64 Imaginary = 0;
};
ComplexValue Multiply(ComplexValue first, ComplexValue second)
{
    return {first.Real * second.Real - first.Imaginary * second.Imaginary,
            first.Real * second.Imaginary + first.Imaginary * second.Real};
}
ComplexValue ComputeSquareRoot(ComplexValue value)
{
    const float64 magnitude = math::Sqrt(math::Sqrt(value.Real * value.Real + value.Imaginary * value.Imaginary));
    const float64 angle = math::Atan2(value.Imaginary, value.Real) * 0.5;
    return {magnitude * math::Cos(angle), magnitude * math::Sin(angle)};
}
/// A distant source's declared beam: its source plane's distance D from the receiver and its wavelength.
struct DistantBeam final
{
    float64 SourceDistanceWorld = 0;
    float64 WavelengthWorld = 0;
};
/// beta of the declared beam at the screen: the waist Sigma^2 = D / k at the receiver, d before it.
ComplexValue ComputeBeta(const DistantBeam& beam)
{
    const float64 sourceDistanceWorld = beam.SourceDistanceWorld;
    const float64 wavelengthWorld = beam.WavelengthWorld;
    const float64 wavenumber = 2 * math::kPi / wavelengthWorld;
    const float64 sigmaWorldSquared = sourceDistanceWorld / wavenumber;
    const float64 correlation = -SCREEN_TO_RECEIVER_WORLD / wavenumber;
    const float64 denominator = sigmaWorldSquared * sigmaWorldSquared + correlation * correlation;
    return {sigmaWorldSquared / denominator, -correlation / denominator - wavenumber / SCREEN_TO_RECEIVER_WORLD};
}
/// sqrt(beta / 2pi) times the integral of exp(-beta x^2 / 2) over the open interval.
WaveField EvaluateGaussianOpening(const OpenInterval& open, ComplexValue beta)
{
    const float64 limit = math::Sqrt(2 * TAIL_EXPONENT / beta.Real);
    const float64 low = math::Max(open.LowWorld, -limit);
    const float64 high = math::Min(open.HighWorld, limit);
    if (low >= high)
    {
        return {};
    }
    const float64 step = (high - low) / static_cast<float64>(SIMPSON_INTERVALS);
    ComplexValue sum{};
    for (usize index = 0; index <= SIMPSON_INTERVALS; ++index)
    {
        const float64 x = low + static_cast<float64>(index) * step;
        const float64 weight = index == 0 || index == SIMPSON_INTERVALS ? 1 : (index % 2 == 1 ? 4 : 2);
        const float64 magnitude = math::Exp(-beta.Real * x * x * 0.5);
        const float64 phase = -beta.Imaginary * x * x * 0.5;
        sum.Real += weight * magnitude * math::Cos(phase);
        sum.Imaginary += weight * magnitude * math::Sin(phase);
    }
    const ComplexValue root = ComputeSquareRoot({beta.Real / (2 * math::kPi), beta.Imaginary / (2 * math::kPi)});
    const ComplexValue field = Multiply(root, {sum.Real * step / 3, sum.Imaginary * step / 3});
    return {field.Real, field.Imaginary};
}
/// The open interval of `screen` for a receiver at receiverX.
OpenInterval GetOpenInterval(Screen screen, float64 receiverX)
{
    constexpr float64 UNBOUNDED_WORLD = static_cast<float64>(FAR_EDGE_WORLD);
    if (screen == Screen::KnifeEdge)
    {
        return { .LowWorld = -receiverX, .HighWorld = UNBOUNDED_WORLD };
    }
    return
    {
        .LowWorld = -static_cast<float64>(SLIT_HALF_WIDTH_WORLD) - receiverX,
        .HighWorld = static_cast<float64>(SLIT_HALF_WIDTH_WORLD) - receiverX,
    };
}
/// Distance of the virtual source plane above the receiver at receiverX.
float64 GetSourceDistance(const internal::ReferenceSceneData& scene, float64 receiverX, float64 wavelengthWorld)
{
    float64 distanceWorld = 0;
    REQUIRE(internal::TryMakeDistantWaveSourceDistance(scene,
                                                       MakeReceiver(receiverX),
                                                       TOWARD_LIGHT_WORLD,
                                                       wavelengthWorld,
                                                       distanceWorld) == true);
    return distanceWorld;
}
float64 GetReceiverX(int32 step)
{
    return (static_cast<float64>(step) + 0.5) * RECEIVER_STEP_WORLD;
}
} // namespace

TEST_CASE("A plane-wave UTD edge field is the limit of a receding point source", "[renderer][wave-distant][wave-utd]")
{
    // An edge along y at x = 0 bounding a half plane towards -x, met obliquely so that the Keller cone is not a plane.
    internal::UtdEdge edge;
    edge.BeginWorld = {0, -1, 0};
    edge.EndWorld = {0, 1, 0};
    edge.FaceDirectionsWorld[0] = {-1, 0, 0};
    edge.FaceCount = 1;
    const math::Vector3d unnormalized{0.3, 0.2, -1};
    const math::Vector3d propagationWorld = unnormalized * (1 / math::Sqrt(math::Dot(unnormalized, unnormalized)));
    for (const float64 receiverX : StaticArray<float64, 3>{{-0.05, 0.02, 0.08}})
    {
        const math::Vector3d receiverWorld{receiverX + 0.3, 0.2, -1};
        CAPTURE(receiverX);
        const internal::UtdEdgeField plane =
            internal::EvaluateUtdPlaneWaveEdgeField(edge,
                                                    { .PropagationWorld = propagationWorld },
                                                    receiverWorld,
                                                    EDGE_WAVELENGTH_WORLD);
        REQUIRE(plane.IsDiffracting == true);
        const internal::UtdEdgeField near =
            internal::EvaluateUtdEdgeField(edge,
                                           receiverWorld - propagationWorld * NEAR_SOURCE_WORLD,
                                           receiverWorld,
                                           EDGE_WAVELENGTH_WORLD);
        const internal::UtdEdgeField receded =
            internal::EvaluateUtdEdgeField(edge,
                                           receiverWorld - propagationWorld * RECEDED_SOURCE_WORLD,
                                           receiverWorld,
                                           EDGE_WAVELENGTH_WORLD);
        REQUIRE(near.IsDiffracting == true);
        REQUIRE(receded.IsDiffracting == true);
        const float64 nearError = MeasureDistance(near.Field, plane.Field);
        const float64 recededError = MeasureDistance(receded.Field, plane.Field);
        CAPTURE(plane.Field.Real, plane.Field.Imaginary, nearError, recededError);
        CHECK(recededError < RECEDED_FIELD_TOLERANCE);
        CHECK(recededError * CONVERGENCE_RATIO < nearError);
        const math::Vector3d pointDelta = receded.PointWorld - plane.PointWorld;
        CHECK(math::Sqrt(math::Dot(pointDelta, pointDelta)) < RECEDED_FIELD_TOLERANCE);
    }
    // A plane wave running along the edge meets no Keller cone.
    CHECK(internal::EvaluateUtdPlaneWaveEdgeField(edge,
                                                  { .PropagationWorld = {0, 1, 0} },
                                                  {0.1, 0, -1},
                                                  EDGE_WAVELENGTH_WORLD)
              .IsDiffracting == false);
}

TEST_CASE("Distant UTD connections match plane-wave Fresnel diffraction by a knife edge and a slit",
          "[renderer][wave-distant][wave-utd]")
{
    const float64 scale = ComputeFresnelScale(EDGE_WAVELENGTH_WORLD);
    SECTION("Knife edge")
    {
        const internal::ReferenceSceneData scene = MakeScene(Screen::KnifeEdge, false);
        for (int32 step = -RECEIVER_STEPS; step <= RECEIVER_STEPS; ++step)
        {
            const float64 receiverX = GetReceiverX(step);
            const float64 v = -receiverX * scale;
            if (v < KNIFE_EDGE_MINIMUM_V || v > KNIFE_EDGE_MAXIMUM_V)
            {
                continue;
            }
            const float64 actual = MeasurePower(EvaluateDistant(scene, receiverX, Operator::UtdEdgeDiffraction));
            const float64 expected = MeasurePower(EvaluateFresnelEdge(v));
            CAPTURE(receiverX, v, actual, expected);
            CHECK(math::Abs(actual - expected) < KNIFE_EDGE_RELATIVE_TOLERANCE * expected);
        }
    }
    SECTION("Slit")
    {
        const internal::ReferenceSceneData scene = MakeScene(Screen::Slit, false);
        for (int32 step = -RECEIVER_STEPS; step < RECEIVER_STEPS; ++step)
        {
            const float64 receiverX = GetReceiverX(step);
            const OpenInterval open = GetOpenInterval(Screen::Slit, receiverX);
            const float64 actual = MeasurePower(EvaluateDistant(scene, receiverX, Operator::UtdEdgeDiffraction));
            const float64 expected = MeasurePower(EvaluatePlaneWaveOpening(open, EDGE_WAVELENGTH_WORLD));
            CAPTURE(receiverX, actual, expected);
            CHECK(math::Abs(actual - expected) < SLIT_POWER_TOLERANCE);
        }
    }
}

TEST_CASE("Distant Fraunhofer connections match the declared beam and approach the plane wave",
          "[renderer][wave-distant][wave-fraunhofer]")
{
    for (const Screen screen : StaticArray<Screen, 2>{{Screen::KnifeEdge, Screen::Slit}})
    {
        const internal::ReferenceSceneData scene = MakeScene(screen, false);
        for (int32 step = -RECEIVER_STEPS; step < RECEIVER_STEPS; ++step)
        {
            const float64 receiverX = GetReceiverX(step);
            const OpenInterval open = GetOpenInterval(screen, receiverX);
            const ComplexValue beta = ComputeBeta(
            {
                .SourceDistanceWorld = GetSourceDistance(scene, receiverX, EDGE_WAVELENGTH_WORLD),
                .WavelengthWorld = EDGE_WAVELENGTH_WORLD,
            });
            const WaveField expected = EvaluateGaussianOpening(open, beta);
            const WaveField actual = EvaluateDistant(scene, receiverX, Operator::FraunhoferEdgeDiffraction);
            CAPTURE(static_cast<uint32>(screen),
                    receiverX,
                    actual.Real,
                    actual.Imaginary,
                    expected.Real,
                    expected.Imaginary);
            CHECK(MeasureDistance(actual, expected) < FRAUNHOFER_FIELD_TOLERANCE);
        }
    }
    // With the source plane 640 m away, the Fraunhofer beam over the screen 1 m from the receiver is a plane wave.
    const internal::ReferenceSceneData scene = MakeScene(Screen::Slit, true);
    const float64 sourceDistanceWorld = GetSourceDistance(scene, 0, EDGE_WAVELENGTH_WORLD);
    CHECK(sourceDistanceWorld > static_cast<float64>(MARKER_Z_WORLD));
    for (int32 step = -RECEIVER_STEPS; step < RECEIVER_STEPS; ++step)
    {
        const float64 receiverX = GetReceiverX(step);
        const OpenInterval open = GetOpenInterval(Screen::Slit, receiverX);
        const float64 actual = MeasurePower(EvaluateDistant(scene, receiverX, Operator::FraunhoferEdgeDiffraction));
        const float64 expected = MeasurePower(EvaluatePlaneWaveOpening(open, EDGE_WAVELENGTH_WORLD));
        CAPTURE(receiverX, actual, expected);
        CHECK(math::Abs(actual - expected) < PLANE_WAVE_POWER_TOLERANCE);
    }
}

TEST_CASE("Distant lattice connections diffract the declared beam as finely as finite ones",
          "[renderer][wave-distant][wave-connection]")
{
    // The finite comparison: a point source D - d above the same knife edge, so its mode has the distant beam's waist.
    const internal::ReferenceSceneData scene = MakeScene(Screen::KnifeEdge, false);
    const float64 wavenumber = 2 * math::kPi / LATTICE_WAVELENGTH_WORLD;
    float64 distantWorst = 0;
    float64 finiteWorst = 0;
    for (int32 step = -RECEIVER_STEPS; step < RECEIVER_STEPS; ++step)
    {
        const float64 receiverX = GetReceiverX(step);
        const OpenInterval open = GetOpenInterval(Screen::KnifeEdge, receiverX);
        const float64 sourceDistanceWorld = GetSourceDistance(scene, receiverX, LATTICE_WAVELENGTH_WORLD);
        const WaveField distant = EvaluateDistant(scene, receiverX, Operator::AngularSpectrum);
        distantWorst =
            math::Max(distantWorst,
                      MeasureDistance(distant,
                                      EvaluateGaussianOpening(open,
                                                              ComputeBeta(
                                                              {
                                                                  .SourceDistanceWorld = sourceDistanceWorld,
                                                                  .WavelengthWorld = LATTICE_WAVELENGTH_WORLD,
                                                              }))));
        const float64 sourceHeightWorld = sourceDistanceWorld - SCREEN_TO_RECEIVER_WORLD;
        WaveField finite;
        REQUIRE(internal::EvaluateWaveConnectionToReceiver(scene,
                                                           {receiverX, 0, sourceHeightWorld},
                                                           MakeReceiver(receiverX),
                                                           {0, 0, -1},
                                                           sourceDistanceWorld,
                                                           LATTICE_WAVELENGTH_WORLD,
                                                           finite) == rhi::RasterStatus::Ready);
        // beta = 1 / (Sigma^2 + i z / k) - i k / d, with the screen at depth z = D - d from the finite source.
        const float64 sigmaWorldSquared = sourceDistanceWorld / wavenumber;
        const float64 correlation = sourceHeightWorld / wavenumber;
        const float64 denominator = sigmaWorldSquared * sigmaWorldSquared + correlation * correlation;
        const ComplexValue finiteBeta{sigmaWorldSquared / denominator,
                                      -correlation / denominator - wavenumber / SCREEN_TO_RECEIVER_WORLD};
        finiteWorst = math::Max(finiteWorst, MeasureDistance(finite, EvaluateGaussianOpening(open, finiteBeta)));
    }
    CAPTURE(distantWorst, finiteWorst);
    CHECK(distantWorst < finiteWorst + LATTICE_RELATIVE_MARGIN);
    // The half plane through the axis.
    CHECK(math::Abs(MeasurePower(EvaluateDistant(scene, 0, Operator::AngularSpectrum)) - BOUNDARY_POWER) <
          BOUNDARY_TOLERANCE);
}

TEST_CASE("Distant source planes lie beyond the scene and keep the open and opaque limits", "[renderer][wave-distant]")
{
    internal::ReferenceSceneData empty;
    float64 distanceWorld = 0;
    REQUIRE(internal::TryMakeDistantWaveSourceDistance(empty,
                                                       {0, 0, 0},
                                                       TOWARD_LIGHT_WORLD,
                                                       EDGE_WAVELENGTH_WORLD,
                                                       distanceWorld) == true);
    CHECK(distanceWorld == LUDUS_WAVE_DISTANT_SOURCE_MIN_WAVELENGTHS * EDGE_WAVELENGTH_WORLD);
    const internal::ReferenceSceneData scene = MakeScene(Screen::KnifeEdge, false);
    // The knife edge's bounds [-2, 0] x [-2, 2] x [0, 0] have a sphere of radius sqrt(5) about (-1, 0, 0); the plane
    // lies past its tangent plane by four endpoint escapes of two wavelengths.
    const float64 expectedWorld =
        SCREEN_TO_RECEIVER_WORLD + math::Sqrt(5.0) +
        LUDUS_WAVE_DISTANT_SOURCE_MARGIN_ESCAPES * LUDUS_WAVE_CONNECTION_BALLISTIC_WAVELENGTHS * EDGE_WAVELENGTH_WORLD;
    CHECK(math::Abs(GetSourceDistance(scene, 0, EDGE_WAVELENGTH_WORLD) - expectedWorld) < 1e-6);
    const internal::WaveConnectionChain chain = MakeDistantChain(scene, 0, Operator::UtdEdgeDiffraction);
    REQUIRE(chain.LegCount == 1);
    CHECK(chain.IsDistantSource == true);
    CHECK(chain.Legs[0].DirectionWorld.Z == -1);
    CHECK(math::Abs(chain.Legs[0].BeginWorld.Z - (expectedWorld - SCREEN_TO_RECEIVER_WORLD)) < 1e-6);
    // The waist lies at the receiver, so the envelope is the cylinder of the lattice window.
    const float64 wavenumber = 2 * math::kPi / EDGE_WAVELENGTH_WORLD;
    const internal::WaveEnvelope envelope = internal::MakeWaveEnvelope(
    {
        .SigmaWorldSquared = expectedWorld / wavenumber,
        .DistanceWorld = expectedWorld,
        .IsDistantSource = true,
    });
    CHECK(envelope.Slope == 0);
    CHECK(math::Abs(envelope.SourceRadiusWorld - LUDUS_WAVE_CONNECTION_TAIL_DEVIATIONS * math::Sqrt(2.0) *
                                                     math::Sqrt(expectedWorld / wavenumber)) < 1e-12);
    for (const Operator connection : StaticArray<Operator, 3>{
             {Operator::AngularSpectrum, Operator::UtdEdgeDiffraction, Operator::FraunhoferEdgeDiffraction}})
    {
        CAPTURE(static_cast<uint32>(connection));
        // Far from the edge on the lit side the beam is unobstructed; deep in the shadow it is blocked.
        const WaveField open = EvaluateDistant(scene, 1, connection);
        CHECK(open.Real == 1);
        CHECK(open.Imaginary == 0);
        const WaveField blocked = EvaluateDistant(scene, -1, connection);
        CHECK(blocked.Real == 0);
        CHECK(blocked.Imaginary == 0);
        const WaveField unobstructed = EvaluateDistant(empty, 0, connection);
        CHECK(unobstructed.Real == 1);
        CHECK(unobstructed.Imaginary == 0);
    }
}

TEST_CASE("A distant relay through a mirror diffracts the plane wave at the unfolded distance",
          "[renderer][wave-distant][wave-relay]")
{
    // A mirror at z = 0 and a knife edge at z = 0.5 covering x < 0. The camera ray from a receiver at z = 0.25 reflects
    // at the mirror and escapes upwards past the edge: the unfolded distance from the edge to the receiver is 0.75.
    constexpr float32 MIRROR_HALF_WORLD = 2;
    constexpr float32 EDGE_HEIGHT_WORLD = 0.5F;
    constexpr float32 RECEIVER_HEIGHT_WORLD = 0.25F;
    constexpr float64 UNFOLDED_WORLD = 0.75;
    internal::ReferenceSceneData scene;
    AddTriangle(scene,
                {-MIRROR_HALF_WORLD, -MIRROR_HALF_WORLD, 0},
                {MIRROR_HALF_WORLD, -MIRROR_HALF_WORLD, 0},
                {MIRROR_HALF_WORLD, MIRROR_HALF_WORLD, 0});
    AddTriangle(scene,
                {-MIRROR_HALF_WORLD, -MIRROR_HALF_WORLD, 0},
                {MIRROR_HALF_WORLD, MIRROR_HALF_WORLD, 0},
                {-MIRROR_HALF_WORLD, MIRROR_HALF_WORLD, 0});
    AddTriangle(scene,
                {-FAR_EDGE_WORLD, -SCREEN_HALF_HEIGHT_WORLD, EDGE_HEIGHT_WORLD},
                {0, -SCREEN_HALF_HEIGHT_WORLD, EDGE_HEIGHT_WORLD},
                {0, SCREEN_HALF_HEIGHT_WORLD, EDGE_HEIGHT_WORLD});
    AddTriangle(scene,
                {-FAR_EDGE_WORLD, -SCREEN_HALF_HEIGHT_WORLD, EDGE_HEIGHT_WORLD},
                {0, SCREEN_HALF_HEIGHT_WORLD, EDGE_HEIGHT_WORLD},
                {-FAR_EDGE_WORLD, SCREEN_HALF_HEIGHT_WORLD, EDGE_HEIGHT_WORLD});
    REQUIRE(internal::BuildReferenceBvh(scene) == rhi::RasterStatus::Ready);
    const float64 scale = math::Sqrt(2 / (EDGE_WAVELENGTH_WORLD * UNFOLDED_WORLD));
    for (int32 step = -RECEIVER_STEPS; step <= RECEIVER_STEPS; ++step)
    {
        const float32 receiverX = static_cast<float32>(GetReceiverX(step));
        const float64 v = -static_cast<float64>(receiverX) * scale;
        if (v < KNIFE_EDGE_MINIMUM_V || v > KNIFE_EDGE_MAXIMUM_V)
        {
            continue;
        }
        internal::ReferenceOpticalRelay relay;
        internal::BeginWaveRelay(relay, {receiverX, 0, RECEIVER_HEIGHT_WORLD});
        internal::AppendWaveRelayEvent(relay, false, 1.5F, false, true, {receiverX, 0, 0});
        internal::WaveConnectionChain chain;
        REQUIRE(
            internal::TryMakeDistantWaveRelayChain(scene, relay, TOWARD_LIGHT_WORLD, EDGE_WAVELENGTH_WORLD, chain) ==
            true);
        REQUIRE(chain.LegCount == 2);
        CHECK(chain.IsDistantSource == true);
        CHECK(chain.Legs[1].IsReflectedEntry == true);
        const float64 actual = MeasurePower(EvaluateChain(scene, chain, Operator::UtdEdgeDiffraction));
        const float64 expected = MeasurePower(EvaluateFresnelEdge(v));
        CAPTURE(receiverX, v, actual, expected);
        CHECK(math::Abs(actual - expected) < KNIFE_EDGE_RELATIVE_TOLERANCE * expected);
    }
}
