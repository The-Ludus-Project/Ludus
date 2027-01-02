#include "../src/internal/reference_data.h"
#include "../src/internal/wave_connection.h"
#include "../src/internal/wave_edge_diffraction.h"
#include "wave_diffraction_reference.h"
#include "wave_fresnel_reference.h"
#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

// Independent checks of the UTD edge operator. The references below integrate Fresnel integrals by composite
// Simpson quadrature with an asymptotic tail; they share no code or series with the production evaluation.
// Geometry follows the knife-edge, right-angle wedge and double-slit scenes in tests/scenes/diffraction.
namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace internal = ludus::graphics::renderer::internal;
namespace rhi = ludus::graphics::rhi;
using ludus::graphics::renderer::WaveField;
using wave_test::EvaluateFresnelEdge;
using wave_test::IntegrateFresnelTail;

constexpr float64 DESIGN_WAVELENGTH_WORLD = 0.005;
constexpr math::Vector3d CENTRED_SOURCE_WORLD{0, 0, 0.5};
constexpr float64 RECEIVER_PLANE_WORLD = -1;
/// Distances from the source to the screen and from the screen to the receiver plane, along z.
constexpr float64 SOURCE_TO_SCREEN_WORLD = 0.5;
constexpr float64 SCREEN_TO_RECEIVER_WORLD = 1;
/// Absolute agreement of G with the reference: both are accurate far below this.
constexpr float64 TRANSITION_TOLERANCE = 1e-8;
/// Knife-edge sweep: Fresnel numbers v over which incident-term UTD and Fresnel-Kirchhoff agree within the
/// relative power tolerance (deep shadow and the first lit fringes).
constexpr float64 KNIFE_EDGE_MINIMUM_V = -1.2;
constexpr float64 KNIFE_EDGE_MAXIMUM_V = 3.5;
constexpr float64 KNIFE_EDGE_RELATIVE_TOLERANCE = 0.015;
constexpr float64 RECEIVER_STEP_WORLD = 0.01;
constexpr int32 RECEIVER_STEPS = 30;
/// Half power at the shadow boundary, with both GO and diffraction evaluated just either side of it.
constexpr float64 BOUNDARY_POWER = 0.25;
constexpr float64 BOUNDARY_OFFSET_WORLD = 1e-7;
constexpr float64 BOUNDARY_TOLERANCE = 1e-3;
/// Reciprocity holds to rounding: the coefficient is symmetric in the source and receiver angles.
constexpr float64 RECIPROCITY_TOLERANCE = 1e-12;

WaveField AddFields(WaveField first, WaveField second)
{
    return {first.Real + second.Real, first.Imaginary + second.Imaginary};
}
float64 MeasurePower(WaveField field)
{
    return field.Real * field.Real + field.Imaginary * field.Imaginary;
}
/// Fresnel-Kirchhoff field ratio through an opening between Fresnel numbers lowV and highV.
WaveField EvaluateFresnelOpening(float64 lowV, float64 highV)
{
    const WaveField low = EvaluateFresnelEdge(lowV);
    const WaveField high = EvaluateFresnelEdge(highV);
    return {low.Real - high.Real, low.Imaginary - high.Imaginary};
}
/// A receiver on the sweep and where its straight line from the centred source crosses the screen.
struct SweepPoint final
{
    float64 LineX = 0;
    float64 ReceiverX = 0;
};
/// Fresnel number of an edge at transverse offset `edgeWorld` from the straight line of `point`, using that line's
/// two path lengths.
float64 ComputeFresnelNumber(float64 edgeWorld, const SweepPoint& point)
{
    const float64 lineX = point.LineX;
    const float64 sourceToScreen = math::Sqrt(lineX * lineX + SOURCE_TO_SCREEN_WORLD * SOURCE_TO_SCREEN_WORLD);
    const float64 receiverOffset = point.ReceiverX - lineX;
    const float64 screenToReceiver =
        math::Sqrt(receiverOffset * receiverOffset + SCREEN_TO_RECEIVER_WORLD * SCREEN_TO_RECEIVER_WORLD);
    return edgeWorld * math::Sqrt(2 * (sourceToScreen + screenToReceiver) /
                                  (DESIGN_WAVELENGTH_WORLD * sourceToScreen * screenToReceiver));
}
/// Where the straight line from the centred source to (x, 0, receiver plane) crosses the screen.
float64 ProjectToScreen(float64 receiverX)
{
    return receiverX * SOURCE_TO_SCREEN_WORLD / (SOURCE_TO_SCREEN_WORLD + SCREEN_TO_RECEIVER_WORLD);
}
/// A straight edge along +y through x at z = 0, bounding a half-plane that extends along faceDirectionWorld.
internal::UtdEdge MakeScreenEdge(float64 x, math::Vector3d faceDirectionWorld)
{
    internal::UtdEdge edge;
    edge.BeginWorld = {x, -1, 0};
    edge.EndWorld = {x, 1, 0};
    edge.FaceDirectionsWorld[0] = faceDirectionWorld;
    edge.FaceCount = 1;
    return edge;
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
/// A screen rectangle at z = 0 between two x values, as two triangles sharing a flat diagonal.
void AddScreenRectangle(internal::ReferenceSceneData& inoutScene, float32 left, float32 right)
{
    constexpr float32 HALF_HEIGHT_WORLD = 2;
    AddTriangle(inoutScene,
                {left, -HALF_HEIGHT_WORLD, 0},
                {right, -HALF_HEIGHT_WORLD, 0},
                {right, HALF_HEIGHT_WORLD, 0});
    AddTriangle(inoutScene, {left, -HALF_HEIGHT_WORLD, 0}, {right, HALF_HEIGHT_WORLD, 0}, {left, HALF_HEIGHT_WORLD, 0});
}
/// UTD connection from the centred source to (x, 0, receiver plane).
WaveField EvaluateSceneConnection(const internal::ReferenceSceneData& scene, float64 receiverX)
{
    const math::Vector3d receiverWorld{receiverX, 0, RECEIVER_PLANE_WORLD};
    const math::Vector3d deltaWorld = receiverWorld - CENTRED_SOURCE_WORLD;
    const float64 distanceWorld = math::Sqrt(math::Dot(deltaWorld, deltaWorld));
    WaveField field;
    REQUIRE(internal::EvaluateUtdConnectionToReceiver(scene,
                                                      CENTRED_SOURCE_WORLD,
                                                      receiverWorld,
                                                      deltaWorld * (1 / distanceWorld),
                                                      distanceWorld,
                                                      DESIGN_WAVELENGTH_WORLD,
                                                      field) == rhi::RasterStatus::Ready);
    return field;
}
} // namespace

TEST_CASE("The UTD transition ratio matches an independent quadrature and its limits", "[renderer][wave-utd]")
{
    constexpr usize ARGUMENT_COUNT = 12;
    constexpr StaticArray<float64, ARGUMENT_COUNT> ARGUMENTS{{0, 1e-6, 0.01, 0.1, 0.5, 1, 2.2, 2.25, 2.3, 5, 30, 1000}};
    for (const float64 argument : ARGUMENTS)
    {
        CAPTURE(argument);
        // G(X) = 2i exp(iX) times the integral of exp(-i t^2) from sqrt(X) to infinity.
        const WaveField integral = IntegrateFresnelTail(math::Sqrt(argument));
        const WaveField rotated{math::Cos(argument) * integral.Real - math::Sin(argument) * integral.Imaginary,
                                math::Cos(argument) * integral.Imaginary + math::Sin(argument) * integral.Real};
        const WaveField expected{-2 * rotated.Imaginary, 2 * rotated.Real};
        const WaveField actual = internal::EvaluateUtdTransitionRatio(argument);
        CHECK(math::Abs(actual.Real - expected.Real) < TRANSITION_TOLERANCE);
        CHECK(math::Abs(actual.Imaginary - expected.Imaginary) < TRANSITION_TOLERANCE);
    }
    const WaveField origin = internal::EvaluateUtdTransitionRatio(0);
    CHECK(math::Abs(origin.Real - math::Sqrt(math::kPi * 0.5)) < TRANSITION_TOLERANCE);
    CHECK(math::Abs(origin.Imaginary - math::Sqrt(math::kPi * 0.5)) < TRANSITION_TOLERANCE);
    // F(X) = sqrt(X) G(X) tends to 1 + i / (2X).
    constexpr float64 LARGE_ARGUMENT = 1e6;
    const WaveField large = internal::EvaluateUtdTransitionRatio(LARGE_ARGUMENT);
    CHECK(math::Abs(large.Real * math::Sqrt(LARGE_ARGUMENT) - 1) < TRANSITION_TOLERANCE);
    CHECK(math::Abs(large.Imaginary * math::Sqrt(LARGE_ARGUMENT) - 0.5 / LARGE_ARGUMENT) < TRANSITION_TOLERANCE);
}

TEST_CASE("A UTD knife edge matches Fresnel-Kirchhoff diffraction and halves the field at its shadow boundary",
          "[renderer][wave-utd]")
{
    // The screen covers x <= 0 at z = 0; the receiver is lit for x > 0.
    const internal::UtdEdge edge = MakeScreenEdge(0, {-1, 0, 0});
    for (int32 step = -RECEIVER_STEPS; step <= RECEIVER_STEPS; ++step)
    {
        const float64 receiverX = static_cast<float64>(step) * RECEIVER_STEP_WORLD;
        const float64 lineX = ProjectToScreen(receiverX);
        const float64 v = ComputeFresnelNumber(-lineX, {lineX, receiverX});
        if (v < KNIFE_EDGE_MINIMUM_V || v > KNIFE_EDGE_MAXIMUM_V || step == 0)
        {
            continue;
        }
        const internal::UtdEdgeField diffracted = internal::EvaluateUtdEdgeField(edge,
                                                                                 CENTRED_SOURCE_WORLD,
                                                                                 {receiverX, 0, RECEIVER_PLANE_WORLD},
                                                                                 DESIGN_WAVELENGTH_WORLD);
        REQUIRE(diffracted.IsDiffracting == true);
        const WaveField ballistic{lineX > 0 ? 1.0 : 0.0, 0};
        const float64 actual = MeasurePower(AddFields(ballistic, diffracted.Field));
        const float64 expected = MeasurePower(EvaluateFresnelEdge(v));
        CAPTURE(receiverX, v, actual, expected);
        CHECK(math::Abs(actual - expected) < KNIFE_EDGE_RELATIVE_TOLERANCE * expected);
        // The diffraction point lies on the edge where the straight line crosses its y.
        CHECK(math::Abs(diffracted.PointWorld.X) < RECIPROCITY_TOLERANCE);
        CHECK(math::Abs(diffracted.PointWorld.Y) < RECIPROCITY_TOLERANCE);
    }
    for (const float64 side : StaticArray<float64, 2>{{-1, 1}})
    {
        const float64 receiverX = side * BOUNDARY_OFFSET_WORLD;
        const internal::UtdEdgeField diffracted = internal::EvaluateUtdEdgeField(edge,
                                                                                 CENTRED_SOURCE_WORLD,
                                                                                 {receiverX, 0, RECEIVER_PLANE_WORLD},
                                                                                 DESIGN_WAVELENGTH_WORLD);
        const WaveField ballistic{side > 0 ? 1.0 : 0.0, 0};
        CHECK(math::Abs(MeasurePower(AddFields(ballistic, diffracted.Field)) - BOUNDARY_POWER) < BOUNDARY_TOLERANCE);
    }
}

TEST_CASE("A wave connection field adds a mesh edge's UTD field to the direct field", "[renderer][wave-utd]")
{
    // The knife-edge screen as a mesh triangle: its third corner lies on the screen's side (-x) of the edge.
    constexpr math::Vector3d SCREEN_CORNER_WORLD{-0.7, 0.3, 0};
    internal::UtdEdge edge;
    REQUIRE(internal::TryMakeUtdEdge({0, -1, 0}, {0, 1, 0}, SCREEN_CORNER_WORLD, {}, 1, edge) == true);
    REQUIRE(edge.FaceCount == 1);
    CHECK(edge.FaceDirectionsWorld[0].X == -1);
    CHECK(edge.FaceDirectionsWorld[0].Y == 0);
    CHECK(edge.FaceDirectionsWorld[0].Z == 0);
    // The direct field is one when lit and zero in shadow, in the UTD field's normalization: the connection's power
    // is Fresnel-Kirchhoff's, and a quarter at the shadow boundary from either side.
    for (int32 step = -RECEIVER_STEPS; step <= RECEIVER_STEPS; ++step)
    {
        const float64 receiverX = static_cast<float64>(step) * RECEIVER_STEP_WORLD;
        const float64 lineX = ProjectToScreen(receiverX);
        const float64 v = ComputeFresnelNumber(-lineX, {lineX, receiverX});
        if (v < KNIFE_EDGE_MINIMUM_V || v > KNIFE_EDGE_MAXIMUM_V || step == 0)
        {
            continue;
        }
        internal::WaveConnectionField connection =
            internal::BeginWaveConnectionField(CENTRED_SOURCE_WORLD,
                                               {receiverX, 0, RECEIVER_PLANE_WORLD},
                                               DESIGN_WAVELENGTH_WORLD,
                                               lineX > 0);
        REQUIRE(internal::AddUtdEdgeToWaveConnectionField(connection, edge) == true);
        CHECK(connection.DiffractingEdgeCount == 1);
        const float64 expected = MeasurePower(EvaluateFresnelEdge(v));
        CAPTURE(receiverX, v, expected);
        CHECK(math::Abs(internal::GetWaveConnectionPower(connection) - expected) <
              KNIFE_EDGE_RELATIVE_TOLERANCE * expected);
    }
    for (const float64 side : StaticArray<float64, 2>{{-1, 1}})
    {
        const float64 receiverX = side * BOUNDARY_OFFSET_WORLD;
        const math::Vector3d receiverWorld{receiverX, 0, RECEIVER_PLANE_WORLD};
        internal::WaveConnectionField connection =
            internal::BeginWaveConnectionField(CENTRED_SOURCE_WORLD, receiverWorld, DESIGN_WAVELENGTH_WORLD, side > 0);
        REQUIRE(internal::AddUtdEdgeToWaveConnectionField(connection, edge) == true);
        CHECK(math::Abs(internal::GetWaveConnectionPower(connection) - BOUNDARY_POWER) < BOUNDARY_TOLERANCE);
    }
    // A distant source: the plane-wave field relative to the plane wave, added to the same direct term.
    const math::Vector3d propagationWorld{0, 0, -1};
    const math::Vector3d litWorld{0.05, 0, RECEIVER_PLANE_WORLD};
    internal::WaveConnectionField distant =
        internal::BeginDistantWaveConnectionField(propagationWorld, litWorld, DESIGN_WAVELENGTH_WORLD, true);
    REQUIRE(internal::AddUtdEdgeToWaveConnectionField(distant, edge) == true);
    const internal::UtdEdgeField plane =
        internal::EvaluateUtdPlaneWaveEdgeField(edge,
                                                {
                                                    .PropagationWorld = propagationWorld,
                                                },
                                                litWorld,
                                                DESIGN_WAVELENGTH_WORLD);
    CHECK(distant.Field.Real == 1 + plane.Field.Real);
    CHECK(distant.Field.Imaginary == plane.Field.Imaginary);
}

TEST_CASE("Mesh edges become UTD edges without winding, and flat or degenerate edges are rejected",
          "[renderer][wave-utd]")
{
    // The right-angle wedge from its two face triangles, in either order: the exterior is the sector holding the
    // source.
    const math::Vector3d beginWorld{0, -1, 0};
    const math::Vector3d endWorld{0, 1, 0};
    const math::Vector3d topCornerWorld{0, 0.2, -0.5};
    const math::Vector3d sideCornerWorld{-0.5, -0.4, 0};
    constexpr math::Vector3d WEDGE_SOURCE_WORLD{-0.5, 0, 0.5};
    const math::Vector3d receiverWorld{1.2, 0, RECEIVER_PLANE_WORLD};
    StaticArray<WaveField, 2> fields{};
    for (usize order = 0; order < 2; ++order)
    {
        internal::UtdEdge edge;
        REQUIRE(internal::TryMakeUtdEdge(beginWorld,
                                         endWorld,
                                         order == 0 ? topCornerWorld : sideCornerWorld,
                                         order == 0 ? sideCornerWorld : topCornerWorld,
                                         2,
                                         edge) == true);
        internal::WaveConnectionField connection =
            internal::BeginWaveConnectionField(WEDGE_SOURCE_WORLD, receiverWorld, DESIGN_WAVELENGTH_WORLD, true);
        REQUIRE(internal::AddUtdEdgeToWaveConnectionField(connection, edge) == true);
        fields[order] = connection.Field;
    }
    CHECK(math::Abs(fields[0].Real - fields[1].Real) < RECIPROCITY_TOLERANCE);
    CHECK(math::Abs(fields[0].Imaginary - fields[1].Imaginary) < RECIPROCITY_TOLERANCE);
    // Two coplanar faces form no silhouette, so a receiver on the source's side keeps its direct field.
    internal::UtdEdge flat;
    REQUIRE(internal::TryMakeUtdEdge(beginWorld, endWorld, {-0.5, 0, 0}, {0.5, 0, 0}, 2, flat) == true);
    internal::WaveConnectionField connection =
        internal::BeginWaveConnectionField(CENTRED_SOURCE_WORLD, {0.3, 0, 1}, DESIGN_WAVELENGTH_WORLD, true);
    CHECK(internal::AddUtdEdgeToWaveConnectionField(connection, flat) == false);
    CHECK(connection.Field.Real == 1);
    CHECK(connection.Field.Imaginary == 0);
    CHECK(connection.DiffractingEdgeCount == 0);
    // A zero-length edge, a third corner on the edge line and unsupported face counts leave the edge empty.
    internal::UtdEdge rejected;
    CHECK(internal::TryMakeUtdEdge(beginWorld, beginWorld, topCornerWorld, {}, 1, rejected) == false);
    CHECK(rejected.FaceCount == 0);
    CHECK(internal::TryMakeUtdEdge(beginWorld, endWorld, {0, 3, 0}, {}, 1, rejected) == false);
    CHECK(rejected.FaceCount == 0);
    CHECK(internal::TryMakeUtdEdge(beginWorld, endWorld, topCornerWorld, sideCornerWorld, 0, rejected) == false);
    CHECK(internal::TryMakeUtdEdge(beginWorld, endWorld, topCornerWorld, sideCornerWorld, 3, rejected) == false);
    CHECK(rejected.FaceCount == 0);
}

TEST_CASE("The free-space field is the reference of relative wave fields", "[renderer][wave-utd]")
{
    // exp(-i k r) / r: a whole number of wavelengths has zero phase, and a quarter more delays it by a quarter turn.
    constexpr float64 WHOLE_WAVELENGTHS = 100;
    const math::Vector3d sourceWorld{0.1, -0.2, 0.3};
    const float64 distanceWorld = WHOLE_WAVELENGTHS * DESIGN_WAVELENGTH_WORLD;
    const WaveField whole = internal::EvaluateWaveFreeSpaceField(sourceWorld,
                                                                 sourceWorld + math::Vector3d{0, distanceWorld, 0},
                                                                 DESIGN_WAVELENGTH_WORLD);
    CHECK(math::Abs(whole.Real - 1 / distanceWorld) < RECIPROCITY_TOLERANCE);
    CHECK(math::Abs(whole.Imaginary) < RECIPROCITY_TOLERANCE);
    const float64 quarterWorld = distanceWorld + DESIGN_WAVELENGTH_WORLD / 4;
    const WaveField quarter = internal::EvaluateWaveFreeSpaceField(sourceWorld,
                                                                   sourceWorld + math::Vector3d{0, 0, quarterWorld},
                                                                   DESIGN_WAVELENGTH_WORLD);
    CHECK(math::Abs(quarter.Real) < RECIPROCITY_TOLERANCE);
    CHECK(math::Abs(quarter.Imaginary + 1 / quarterWorld) < RECIPROCITY_TOLERANCE);
    // Its power falls off as the inverse square of the distance.
    const math::Vector3d receiverWorld{-0.05, 0, RECEIVER_PLANE_WORLD};
    const WaveField reference =
        internal::EvaluateWaveFreeSpaceField(CENTRED_SOURCE_WORLD, receiverWorld, DESIGN_WAVELENGTH_WORLD);
    const math::Vector3d offsetWorld = receiverWorld - CENTRED_SOURCE_WORLD;
    CHECK(math::Abs(MeasurePower(reference) * math::Dot(offsetWorld, offsetWorld) - 1) < RECIPROCITY_TOLERANCE);
    // Degenerate inputs give no field.
    CHECK(MeasurePower(internal::EvaluateWaveFreeSpaceField(sourceWorld, sourceWorld, DESIGN_WAVELENGTH_WORLD)) == 0);
    CHECK(MeasurePower(internal::EvaluateWaveFreeSpaceField(sourceWorld, receiverWorld, 0)) == 0);
}

TEST_CASE("Spectral wavelengths scale the design wavelength of 550 nm light", "[renderer][wave-utd][wave-spectral]")
{
    constexpr float64 BLUE_NANOMETERS = 440;
    CHECK(internal::ScaleWaveWavelengthWorld(DESIGN_WAVELENGTH_WORLD,
                                             LUDUS_WAVE_SPECTRAL_REFERENCE_WAVELENGTH_NANOMETERS) ==
          DESIGN_WAVELENGTH_WORLD);
    CHECK(math::Abs(internal::ScaleWaveWavelengthWorld(DESIGN_WAVELENGTH_WORLD, BLUE_NANOMETERS) -
                    DESIGN_WAVELENGTH_WORLD * BLUE_NANOMETERS / LUDUS_WAVE_SPECTRAL_REFERENCE_WAVELENGTH_NANOMETERS) <
          RECIPROCITY_TOLERANCE);
}

TEST_CASE("A UTD wedge is continuous across its shadow boundary and reciprocal", "[renderer][wave-utd]")
{
    // The right-angle-wedge scene: faces along -z and -x from the +y edge, a 270 degree exterior (n = 3/2).
    internal::UtdEdge edge;
    edge.BeginWorld = {0, -1, 0};
    edge.EndWorld = {0, 1, 0};
    edge.FaceDirectionsWorld[0] = {0, 0, -1};
    edge.FaceDirectionsWorld[1] = {-1, 0, 0};
    edge.FaceCount = 2;
    constexpr math::Vector3d WEDGE_SOURCE_WORLD{-0.5, 0, 0.5};
    // The source centre's direct shadow boundary crosses the receiver plane at x = 1.
    constexpr float64 SHADOW_BOUNDARY_X = 1;
    StaticArray<float64, 2> powers{};
    for (usize side = 0; side < 2; ++side)
    {
        const float64 receiverX = SHADOW_BOUNDARY_X + (side == 0 ? -BOUNDARY_OFFSET_WORLD : BOUNDARY_OFFSET_WORLD);
        const math::Vector3d receiverWorld{receiverX, 0, RECEIVER_PLANE_WORLD};
        const internal::UtdEdgeField forward =
            internal::EvaluateUtdEdgeField(edge, WEDGE_SOURCE_WORLD, receiverWorld, DESIGN_WAVELENGTH_WORLD);
        const internal::UtdEdgeField backward =
            internal::EvaluateUtdEdgeField(edge, receiverWorld, WEDGE_SOURCE_WORLD, DESIGN_WAVELENGTH_WORLD);
        REQUIRE(forward.IsDiffracting == true);
        REQUIRE(backward.IsDiffracting == true);
        CHECK(math::Abs(forward.Field.Real - backward.Field.Real) < RECIPROCITY_TOLERANCE);
        CHECK(math::Abs(forward.Field.Imaginary - backward.Field.Imaginary) < RECIPROCITY_TOLERANCE);
        powers[side] = MeasurePower(AddFields({side == 0 ? 0.0 : 1.0, 0}, forward.Field));
    }
    // The singular term supplies exactly half the ballistic field on either side; the wedge's second incident term
    // adds a small smooth field, so the boundary power is near, not exactly, one quarter.
    constexpr float64 WEDGE_BOUNDARY_TOLERANCE = 0.01;
    CAPTURE(powers[0], powers[1]);
    CHECK(math::Abs(powers[0] - powers[1]) < BOUNDARY_TOLERANCE);
    CHECK(math::Abs(powers[0] - BOUNDARY_POWER) < WEDGE_BOUNDARY_TOLERANCE);
}

TEST_CASE("UTD edges diffract only as exterior silhouettes inside their segment", "[renderer][wave-utd]")
{
    const math::Vector3d receiverWorld{0.1, 0, RECEIVER_PLANE_WORLD};
    internal::UtdEdge edge;
    edge.BeginWorld = {0, -1, 0};
    edge.EndWorld = {0, 1, 0};
    edge.FaceCount = 2;
    SECTION("A flat edge between coplanar faces")
    {
        edge.FaceDirectionsWorld[0] = {-1, 0, 0};
        edge.FaceDirectionsWorld[1] = {1, 0, 0};
        CHECK(internal::EvaluateUtdEdgeField(edge, CENTRED_SOURCE_WORLD, receiverWorld, DESIGN_WAVELENGTH_WORLD)
                  .IsDiffracting == false);
    }
    SECTION("A concave edge")
    {
        // Faces along -z and +x leave a 90 degree exterior that holds the source side.
        edge.FaceDirectionsWorld[0] = {0, 0, 1};
        edge.FaceDirectionsWorld[1] = {1, 0, 0};
        CHECK(internal::EvaluateUtdEdgeField(edge, {0.5, 0, 0.5}, {0.5, 0, 0.25}, DESIGN_WAVELENGTH_WORLD)
                  .IsDiffracting == false);
    }
    SECTION("A receiver inside the wedge")
    {
        // The right-angle wedge occupies x <= 0, z <= 0; its exterior holds the source.
        edge.FaceDirectionsWorld[0] = {0, 0, -1};
        edge.FaceDirectionsWorld[1] = {-1, 0, 0};
        constexpr math::Vector3d WEDGE_SOURCE_WORLD{-0.5, 0, 0.5};
        CHECK(internal::EvaluateUtdEdgeField(edge,
                                             WEDGE_SOURCE_WORLD,
                                             {1, 0, RECEIVER_PLANE_WORLD},
                                             DESIGN_WAVELENGTH_WORLD)
                  .IsDiffracting == true);
        CHECK(internal::EvaluateUtdEdgeField(edge, WEDGE_SOURCE_WORLD, {-0.2, 0, -0.5}, DESIGN_WAVELENGTH_WORLD)
                  .IsDiffracting == false);
    }
    SECTION("A diffraction point past the segment end")
    {
        edge = MakeScreenEdge(0, {-1, 0, 0});
        CHECK(internal::EvaluateUtdEdgeField(edge, {0, 3, 0.5}, {0.1, 3, RECEIVER_PLANE_WORLD}, DESIGN_WAVELENGTH_WORLD)
                  .IsDiffracting == false);
    }
}

TEST_CASE("Scene UTD connections take screen edges from their envelope", "[renderer][wave-utd]")
{
    internal::ReferenceSceneData empty;
    const WaveField open = EvaluateSceneConnection(empty, 0);
    CHECK(open.Real == 1);
    CHECK(open.Imaginary == 0);
    SECTION("Knife edge")
    {
        internal::ReferenceSceneData scene;
        AddScreenRectangle(scene, -2, 0);
        REQUIRE(internal::BuildReferenceBvh(scene) == rhi::RasterStatus::Ready);
        const internal::UtdEdge edge = MakeScreenEdge(0, {-1, 0, 0});
        for (int32 step = -RECEIVER_STEPS; step <= RECEIVER_STEPS; step += 3)
        {
            const float64 receiverX = static_cast<float64>(step) * RECEIVER_STEP_WORLD + RECEIVER_STEP_WORLD * 0.5;
            CAPTURE(receiverX);
            const WaveField actual = EvaluateSceneConnection(scene, receiverX);
            // Only the straight edge diffracts: the shared diagonal is flat, and the outer edges lie outside the
            // envelope. Its single Keller point matches the synthetic edge exactly.
            const internal::UtdEdgeField diffracted =
                internal::EvaluateUtdEdgeField(edge,
                                               CENTRED_SOURCE_WORLD,
                                               {receiverX, 0, RECEIVER_PLANE_WORLD},
                                               DESIGN_WAVELENGTH_WORLD);
            const WaveField expected = AddFields({receiverX > 0 ? 1.0 : 0.0, 0}, diffracted.Field);
            CHECK(math::Abs(actual.Real - expected.Real) < RECIPROCITY_TOLERANCE);
            CHECK(math::Abs(actual.Imaginary - expected.Imaginary) < RECIPROCITY_TOLERANCE);
        }
    }
    SECTION("Double slit")
    {
        // The double-slit scene: two 4 cm openings with centres 20 cm apart. Near the axis the receiver sees only
        // the four edges' fields, which interfere with a fringe spacing of wavelength times screen distance over
        // the separation (25 mm), in step with the Fresnel-Kirchhoff two-slit pattern.
        constexpr float32 OPENING_INNER_WORLD = 0.08F;
        constexpr float32 OPENING_OUTER_WORLD = 0.12F;
        constexpr float32 SCREEN_EXTENT_WORLD = 2;
        internal::ReferenceSceneData scene;
        AddScreenRectangle(scene, -SCREEN_EXTENT_WORLD, -OPENING_OUTER_WORLD);
        AddScreenRectangle(scene, -OPENING_INNER_WORLD, OPENING_INNER_WORLD);
        AddScreenRectangle(scene, OPENING_OUTER_WORLD, SCREEN_EXTENT_WORLD);
        REQUIRE(internal::BuildReferenceBvh(scene) == rhi::RasterStatus::Ready);
        constexpr float64 FRINGE_SPACING_WORLD = 0.025;
        constexpr float64 PATTERN_TOLERANCE = 0.01;
        constexpr float64 MINIMUM_CONTRAST = 10;
        constexpr int32 FRINGE_HALF_STEPS = 4;
        const float64 centre = MeasurePower(EvaluateSceneConnection(scene, 0));
        const float64 dark = MeasurePower(EvaluateSceneConnection(scene, FRINGE_SPACING_WORLD * 0.5));
        const float64 next = MeasurePower(EvaluateSceneConnection(scene, FRINGE_SPACING_WORLD));
        CAPTURE(centre, dark, next);
        CHECK(centre > MINIMUM_CONTRAST * dark);
        CHECK(next > MINIMUM_CONTRAST * dark);
        const float64 innerWorld = static_cast<float64>(OPENING_INNER_WORLD);
        const float64 outerWorld = static_cast<float64>(OPENING_OUTER_WORLD);
        for (int32 step = -FRINGE_HALF_STEPS; step <= FRINGE_HALF_STEPS; ++step)
        {
            const float64 receiverX = static_cast<float64>(step) * FRINGE_SPACING_WORLD * 0.5;
            const float64 lineX = ProjectToScreen(receiverX);
            const WaveField left =
                EvaluateFresnelOpening(ComputeFresnelNumber(-outerWorld - lineX, {lineX, receiverX}),
                                       ComputeFresnelNumber(-innerWorld - lineX, {lineX, receiverX}));
            const WaveField right =
                EvaluateFresnelOpening(ComputeFresnelNumber(innerWorld - lineX, {lineX, receiverX}),
                                       ComputeFresnelNumber(outerWorld - lineX, {lineX, receiverX}));
            const float64 expected = MeasurePower(AddFields(left, right));
            const float64 actual = MeasurePower(EvaluateSceneConnection(scene, receiverX));
            CAPTURE(receiverX, actual, expected);
            CHECK(math::Abs(actual - expected) < PATTERN_TOLERANCE);
        }
    }
    SECTION("Blocked diffracted ray")
    {
        internal::ReferenceSceneData scene;
        AddScreenRectangle(scene, -2, 0);
        // An opaque card wider than the envelope, between the screen and the receiver, blocks the straight ray and
        // the edge's diffracted ray; its own edges lie outside the envelope.
        constexpr float32 CARD_HALF_WIDTH_WORLD = 1;
        constexpr float32 CARD_DEPTH_WORLD = -0.5F;
        AddTriangle(scene,
                    {-CARD_HALF_WIDTH_WORLD, -CARD_HALF_WIDTH_WORLD, CARD_DEPTH_WORLD},
                    {CARD_HALF_WIDTH_WORLD, -CARD_HALF_WIDTH_WORLD, CARD_DEPTH_WORLD},
                    {0, CARD_HALF_WIDTH_WORLD, CARD_DEPTH_WORLD});
        REQUIRE(internal::BuildReferenceBvh(scene) == rhi::RasterStatus::Ready);
        const WaveField field = EvaluateSceneConnection(scene, RECEIVER_STEP_WORLD);
        CHECK(field.Real == 0);
        CHECK(field.Imaginary == 0);
    }
    SECTION("Invalid input preserves the field")
    {
        WaveField field{7, 8};
        CHECK(internal::EvaluateUtdConnectionToReceiver(empty, {0, 0, 0}, {0, 0, 1}, {0, 0, 1}, 1, 0.5, field) ==
              rhi::RasterStatus::InvalidDescription);
        CHECK(field.Real == 7);
        CHECK(field.Imaginary == 8);
    }
}

namespace
{
/// The envelope cone of a straight connection, from its declaration (Steinberg and Pharr, Section 5.1, Eq. 12):
/// footprint 3 * w0 at the source and slope 3 * w0 / L, with w0 = sqrt(L * wavelength / (2 pi)). Computed here
/// independently of MakeWaveEnvelope.
float64 ComputeConeRadius(float64 distanceWorld, float64 depthWorld)
{
    constexpr float64 TAIL_DEVIATIONS = 3;
    const float64 waistWorld = math::Sqrt(distanceWorld * DESIGN_WAVELENGTH_WORLD / (2 * math::kPi));
    return TAIL_DEVIATIONS * waistWorld * (1 + depthWorld / distanceWorld);
}
/// The cylinder the profile used before: the same number of amplitude radii at the receiver, sqrt(2) * w0.
float64 ComputeCylinderRadius(float64 distanceWorld)
{
    return ComputeConeRadius(distanceWorld, 0) * math::Sqrt(2.0);
}
/// A screen at depth z that covers x from left to right, as two triangles sharing a flat diagonal.
void AddScreenRectangleAtDepth(internal::ReferenceSceneData& inoutScene, float32 left, float32 right, float32 z)
{
    constexpr float32 HALF_HEIGHT_WORLD = 2;
    AddTriangle(inoutScene,
                {left, -HALF_HEIGHT_WORLD, z},
                {right, -HALF_HEIGHT_WORLD, z},
                {right, HALF_HEIGHT_WORLD, z});
    AddTriangle(inoutScene, {left, -HALF_HEIGHT_WORLD, z}, {right, HALF_HEIGHT_WORLD, z}, {left, HALF_HEIGHT_WORLD, z});
}
/// Where the connection from the centred source to receiverWorld crosses depth screenZ, and its length.
struct ConnectionCrossing final
{
    float64 DistanceWorld = 0;
    float64 DepthWorld = 0;
    float64 AxisX = 0;
};
ConnectionCrossing CrossConnection(math::Vector3d receiverWorld, float32 screenZ)
{
    const float64 z = static_cast<float64>(screenZ);
    const math::Vector3d deltaWorld = receiverWorld - CENTRED_SOURCE_WORLD;
    const float64 fraction = (CENTRED_SOURCE_WORLD.Z - z) / (CENTRED_SOURCE_WORLD.Z - receiverWorld.Z);
    const float64 distanceWorld = math::Sqrt(math::Dot(deltaWorld, deltaWorld));
    return
    {
        .DistanceWorld = distanceWorld,
        .DepthWorld = fraction * distanceWorld,
        .AxisX = CENTRED_SOURCE_WORLD.X + fraction * deltaWorld.X,
    };
}
} // namespace

TEST_CASE("UTD connections see edges inside an envelope cone that grows along the connection",
          "[renderer][wave-utd][wave-cone]")
{
    // At 5 mm over 1.5 m the waist is w0 = 3.45 cm: the cone's radius grows from 10.4 cm at the source to 20.7 cm at
    // the receiver, through the old cylinder's 14.7 cm at 41% of the way. Receivers stay within 2 cm of the axis so
    // that each edge's Keller point stays on one side of both radii.
    constexpr int32 RECEIVER_HALF_STEPS = 2;
    // Smallest change of the power that the envelope makes, against the field without the edge: measurable with
    // respect to every tolerance of the analytic fixtures above.
    constexpr float64 MEASURABLE_POWER_CHANGE = 0.02;
    SECTION("An edge near the receiver lies inside the grown cone, outside the cylinder")
    {
        constexpr float32 EDGE_X_WORLD = 0.165F;
        constexpr float32 SCREEN_Z_WORLD = -0.7F;
        internal::ReferenceSceneData scene;
        AddScreenRectangleAtDepth(scene, EDGE_X_WORLD, 2, SCREEN_Z_WORLD);
        REQUIRE(internal::BuildReferenceBvh(scene) == rhi::RasterStatus::Ready);
        internal::UtdEdge edge;
        edge.BeginWorld = {static_cast<float64>(EDGE_X_WORLD), -1, static_cast<float64>(SCREEN_Z_WORLD)};
        edge.EndWorld = {static_cast<float64>(EDGE_X_WORLD), 1, static_cast<float64>(SCREEN_Z_WORLD)};
        edge.FaceDirectionsWorld[0] = {1, 0, 0};
        edge.FaceCount = 1;
        float64 largestChange = 0;
        for (int32 step = -RECEIVER_HALF_STEPS; step <= RECEIVER_HALF_STEPS; ++step)
        {
            const float64 receiverX = static_cast<float64>(step) * RECEIVER_STEP_WORLD;
            const ConnectionCrossing crossing = CrossConnection({receiverX, 0, RECEIVER_PLANE_WORLD}, SCREEN_Z_WORLD);
            const float64 radialWorld = static_cast<float64>(EDGE_X_WORLD) - crossing.AxisX;
            CAPTURE(receiverX, radialWorld);
            REQUIRE(radialWorld > ComputeCylinderRadius(crossing.DistanceWorld));
            REQUIRE(radialWorld < ComputeConeRadius(crossing.DistanceWorld, crossing.DepthWorld));
            const WaveField actual = EvaluateSceneConnection(scene, receiverX);
            const internal::UtdEdgeField diffracted =
                internal::EvaluateUtdEdgeField(edge,
                                               CENTRED_SOURCE_WORLD,
                                               {receiverX, 0, RECEIVER_PLANE_WORLD},
                                               DESIGN_WAVELENGTH_WORLD);
            REQUIRE(diffracted.IsDiffracting == true);
            const WaveField expected = AddFields({1, 0}, diffracted.Field);
            CHECK(math::Abs(actual.Real - expected.Real) < RECIPROCITY_TOLERANCE);
            CHECK(math::Abs(actual.Imaginary - expected.Imaginary) < RECIPROCITY_TOLERANCE);
            largestChange = math::Max(largestChange, math::Abs(MeasurePower(actual) - 1));
        }
        CAPTURE(largestChange);
        CHECK(largestChange > MEASURABLE_POWER_CHANGE);
    }
    SECTION("An edge near the source lies outside the narrow cone, inside the cylinder")
    {
        constexpr float32 EDGE_X_WORLD = -0.135F;
        constexpr float32 SCREEN_Z_WORLD = 0.2F;
        internal::ReferenceSceneData scene;
        AddScreenRectangleAtDepth(scene, -2, EDGE_X_WORLD, SCREEN_Z_WORLD);
        REQUIRE(internal::BuildReferenceBvh(scene) == rhi::RasterStatus::Ready);
        internal::UtdEdge edge;
        edge.BeginWorld = {static_cast<float64>(EDGE_X_WORLD), -1, static_cast<float64>(SCREEN_Z_WORLD)};
        edge.EndWorld = {static_cast<float64>(EDGE_X_WORLD), 1, static_cast<float64>(SCREEN_Z_WORLD)};
        edge.FaceDirectionsWorld[0] = {-1, 0, 0};
        edge.FaceCount = 1;
        float64 largestCylinderChange = 0;
        for (int32 step = -RECEIVER_HALF_STEPS; step <= RECEIVER_HALF_STEPS; ++step)
        {
            const float64 receiverX = static_cast<float64>(step) * RECEIVER_STEP_WORLD;
            const ConnectionCrossing crossing = CrossConnection({receiverX, 0, RECEIVER_PLANE_WORLD}, SCREEN_Z_WORLD);
            const float64 radialWorld = crossing.AxisX - static_cast<float64>(EDGE_X_WORLD);
            CAPTURE(receiverX, radialWorld);
            REQUIRE(radialWorld < ComputeCylinderRadius(crossing.DistanceWorld));
            REQUIRE(radialWorld > ComputeConeRadius(crossing.DistanceWorld, crossing.DepthWorld));
            const WaveField actual = EvaluateSceneConnection(scene, receiverX);
            CHECK(actual.Real == 1);
            CHECK(actual.Imaginary == 0);
            // The field the cylinder admitted for the same edge.
            const internal::UtdEdgeField diffracted =
                internal::EvaluateUtdEdgeField(edge,
                                               CENTRED_SOURCE_WORLD,
                                               {receiverX, 0, RECEIVER_PLANE_WORLD},
                                               DESIGN_WAVELENGTH_WORLD);
            REQUIRE(diffracted.IsDiffracting == true);
            largestCylinderChange =
                math::Max(largestCylinderChange, math::Abs(MeasurePower(AddFields({1, 0}, diffracted.Field)) - 1));
        }
        CAPTURE(largestCylinderChange);
        CHECK(largestCylinderChange > MEASURABLE_POWER_CHANGE);
    }
}

// Analytic validation of the UTD operator (issue #1612). The frozen comparison, declared in wave-optics-rendering.md
// ("Analytic validation of the UTD operator"): the 5 mm design wavelength of tests/scenes/diffraction, perfectly
// conducting faces, and fields relative to the incident field at the receiver. The operator keeps only the incident
// shadow-boundary terms, so it reproduces the mean of the soft (Dirichlet) and hard (Neumann) solutions, in which the
// reflected geometric-optics fields and the reflection-boundary terms cancel.
namespace
{
using wave_test::AverageConductingFields;
using wave_test::ConductingFields;
using wave_test::ConductingWedgeObservation;
using wave_test::MakeEdgeArcDirection;

/// Absolute field agreement where the operator and its reference are the same function: the production transition
/// ratio against Simpson quadrature, and binary64 geometry.
constexpr float64 IDENTITY_TOLERANCE = 1e-7;
/// Receiver offset from a shadow boundary, in radians about the edge, and the largest change of the field across it.
/// The field's own gradient at 0.5 m changes it by about k rho times the offset (6e-5); a missed transition jumps by
/// a reflected or incident field of magnitude near one.
constexpr float64 TRANSITION_OFFSET_RADIANS = 1e-7;
constexpr float64 TRANSITION_TOLERANCE_FIELD = 2e-4;
/// Wedge index of the right-angle wedge's 270 degree exterior, and the fixture source's angle from the top face.
constexpr float64 RIGHT_ANGLE_WEDGE_INDEX = 1.5;
constexpr float64 WEDGE_SOURCE_ANGLE = math::kPi / 4;
constexpr float64 HALF_PLANE_INDEX = 2;

float64 MeasureFieldDistance(WaveField first, WaveField second)
{
    return math::Sqrt(MeasurePower({first.Real - second.Real, first.Imaginary - second.Imaginary}));
}
float64 GetDesignWavenumber()
{
    return 2 * math::kPi / DESIGN_WAVELENGTH_WORLD;
}
/// The ballistic field of an incident wave from sourceAngle at receiverAngle: one outside the incident shadow.
float64 MeasureIncidentBallistic(float64 sourceAngle, float64 receiverAngle)
{
    return math::Abs(receiverAngle - sourceAngle) < math::kPi ? 1.0 : 0.0;
}
/// The right-angle wedge of tests/scenes/diffraction: faces along -z and -x from the +y edge through the origin.
internal::UtdEdge MakeRightAngleWedge()
{
    internal::UtdEdge edge;
    edge.BeginWorld = {0, -1, 0};
    edge.EndWorld = {0, 1, 0};
    edge.FaceDirectionsWorld[0] = {0, 0, -1};
    edge.FaceDirectionsWorld[1] = {-1, 0, 0};
    edge.FaceCount = 2;
    return edge;
}
/// The operator's total plane-wave field: the ballistic field plus the edge's diffracted field.
WaveField EvaluateOperatorPlaneWave(const internal::UtdEdge& edge,
                                    math::Vector3d propagationWorld,
                                    math::Vector3d receiverWorld,
                                    float64 ballistic)
{
    const internal::UtdEdgeField diffracted =
        internal::EvaluateUtdPlaneWaveEdgeField(edge,
                                                { .PropagationWorld = propagationWorld },
                                                receiverWorld,
                                                DESIGN_WAVELENGTH_WORLD);
    return {ballistic + diffracted.Field.Real, diffracted.Field.Imaginary};
}
/// Kouyoumjian and Pathak's observation of the right-angle wedge's point source at sourceWorld by a receiver at radius
/// rho and `angle` about the edge (MakeEdgeArcDirection).
ConductingWedgeObservation MakePointSourceWedgeObservation(math::Vector3d sourceWorld, float64 rho, float64 angle)
{
    return wave_test::MakeRightAngleWedgePointObservation(sourceWorld,
                                                          MakeEdgeArcDirection(angle) * rho,
                                                          GetDesignWavenumber());
}
} // namespace

TEST_CASE("A UTD half-plane equals Sommerfeld's exact plane-wave solution at every angle",
          "[renderer][wave-utd][wave-analytic]")
{
    // The knife edge's half-plane covers x <= 0 at z = 0 (face 0 along -x). Receivers circle its edge at 10
    // wavelengths, through the lit region, the incident shadow boundary and the deep shadow behind the screen; the
    // paraxial Fresnel-Kirchhoff comparison above holds only in a narrow window around the boundary. For n = 2 the
    // incident shadow-boundary terms are Sommerfeld's incident-wave term exactly, so the tolerance is numerical.
    const internal::UtdEdge edge = MakeScreenEdge(0, {-1, 0, 0});
    constexpr float64 RHO_WORLD = 10 * DESIGN_WAVELENGTH_WORLD;
    constexpr usize RECEIVER_COUNT = 24;
    struct Incidence final
    {
        /// Angle of the source direction about the edge from the half-plane.
        float64 SourceAngle = 0;
        /// Angle between the propagation direction and the edge.
        float64 EdgeAngle = 0;
    };
    constexpr usize INCIDENCE_COUNT = 3;
    // The fixture's light along -z, a light tilted 30 degrees towards the screen, and the first tilted 30 degrees
    // along the edge, so that diffracted rays leave on Keller's cone.
    const StaticArray<Incidence, INCIDENCE_COUNT> incidences{{
        { .SourceAngle = math::kPi / 2, .EdgeAngle = math::kPi / 2 },
        { .SourceAngle = math::kPi / 3, .EdgeAngle = math::kPi / 2 },
        { .SourceAngle = math::kPi / 2, .EdgeAngle = math::kPi / 3 },
    }};
    float64 largestDifference = 0;
    for (const Incidence& incidence : incidences)
    {
        const math::Vector3d towardSourceWorld =
            MakeEdgeArcDirection(incidence.SourceAngle) * math::Sin(incidence.EdgeAngle) +
            math::Vector3d{0, -math::Cos(incidence.EdgeAngle), 0};
        const float64 distanceWavenumber = GetDesignWavenumber() * RHO_WORLD * math::Sin(incidence.EdgeAngle);
        for (usize index = 0; index < RECEIVER_COUNT; ++index)
        {
            const float64 angle = (static_cast<float64>(index) + 0.5) * 2 * math::kPi / RECEIVER_COUNT;
            const math::Vector3d receiverWorld = MakeEdgeArcDirection(angle) * RHO_WORLD;
            const WaveField actual = EvaluateOperatorPlaneWave(edge,
                                                               towardSourceWorld * -1.0,
                                                               receiverWorld,
                                                               MeasureIncidentBallistic(incidence.SourceAngle, angle));
            const ConductingFields sommerfeld =
                wave_test::EvaluateSommerfeldHalfPlane(incidence.SourceAngle, angle, distanceWavenumber);
            const WaveField expected = AverageConductingFields(sommerfeld);
            const float64 difference = MeasureFieldDistance(actual, expected);
            CAPTURE(incidence.SourceAngle, incidence.EdgeAngle, angle, actual.Real, actual.Imaginary);
            CHECK(difference < IDENTITY_TOLERANCE);
            largestDifference = math::Max(largestDifference, difference);
        }
    }
    CAPTURE(largestDifference);
    // The reference satisfies its boundary conditions: the soft field vanishes on both sides of the screen, and the
    // operator, which keeps neither reflection, is the mean of the two conductors.
    constexpr float64 ON_SCREEN_RADIANS = 1e-9;
    constexpr float64 ON_SCREEN_TOLERANCE = 1e-6;
    const float64 wavenumberRho = GetDesignWavenumber() * RHO_WORLD;
    CHECK(MeasurePower(wave_test::EvaluateSommerfeldHalfPlane(math::kPi / 2, ON_SCREEN_RADIANS, wavenumberRho).Soft) <
          ON_SCREEN_TOLERANCE);
    CHECK(MeasurePower(
              wave_test::EvaluateSommerfeldHalfPlane(math::kPi / 2, 2 * math::kPi - ON_SCREEN_RADIANS, wavenumberRho)
                  .Soft) < ON_SCREEN_TOLERANCE);
}

TEST_CASE("A UTD knife-edge scene under a distant light matches Sommerfeld's half-plane",
          "[renderer][wave-utd][wave-analytic][wave-distant]")
{
    // Matched illumination for the knife-edge fixture: a unit plane wave along -z over the half-plane x <= 0, z = 0,
    // and the receiver wall at z = -1. The scene connection adds the traced ballistic field to the admitted edge's
    // field.
    internal::ReferenceSceneData scene;
    AddScreenRectangle(scene, -2, 0);
    REQUIRE(internal::BuildReferenceBvh(scene) == rhi::RasterStatus::Ready);
    struct Sweep final
    {
        float64 WavelengthWorld = 0;
        float64 HalfWidthWorld = 0;
    };
    constexpr usize SWEEP_COUNT = 2;
    // The 5 mm design wavelength over 10 cm either side of the boundary (up to 3.2 Fresnel units), and 550 nm light
    // over 2 mm (up to 3.8 units).
    const StaticArray<Sweep, SWEEP_COUNT> sweeps{{
        { .WavelengthWorld = DESIGN_WAVELENGTH_WORLD, .HalfWidthWorld = 0.1 },
        { .WavelengthWorld = 550e-9, .HalfWidthWorld = 0.002 },
    }};
    constexpr int32 HALF_STEPS = 10;
    for (const Sweep& sweep : sweeps)
    {
        for (int32 step = -HALF_STEPS; step <= HALF_STEPS; ++step)
        {
            if (step == 0)
            {
                continue;
            }
            const float64 receiverX = sweep.HalfWidthWorld * static_cast<float64>(step) / HALF_STEPS;
            const math::Vector3d receiverWorld{receiverX, 0, RECEIVER_PLANE_WORLD};
            internal::WaveConnectionChain chain;
            REQUIRE(internal::TryMakeDistantWaveConnectionChain(scene,
                                                                receiverWorld,
                                                                {0, 0, 1},
                                                                sweep.WavelengthWorld,
                                                                chain) == true);
            WaveField actual;
            REQUIRE(internal::EvaluateUtdChainConnection(scene, chain, sweep.WavelengthWorld, actual) ==
                    rhi::RasterStatus::Ready);
            const float64 rho = math::Sqrt(math::Dot(receiverWorld, receiverWorld));
            float64 angle = math::Atan2(RECEIVER_PLANE_WORLD, -receiverX);
            angle = angle < 0 ? angle + 2 * math::kPi : angle;
            const WaveField expected = AverageConductingFields(
                wave_test::EvaluateSommerfeldHalfPlane(math::kPi / 2,
                                                       angle,
                                                       2 * math::kPi / sweep.WavelengthWorld * rho));
            CAPTURE(sweep.WavelengthWorld, receiverX, actual.Real, actual.Imaginary, expected.Real, expected.Imaginary);
            CHECK(MeasureFieldDistance(actual, expected) < IDENTITY_TOLERANCE);
        }
    }
}

TEST_CASE("A UTD right-angle wedge is the conducting wedge's polarization mean across both shadow boundaries",
          "[renderer][wave-utd][wave-analytic]")
{
    // The right-angle-wedge fixture's source at (-0.5, 0, 0.5) and virtual receivers on an arc of 0.5 m about its edge,
    // as the scene guide describes. From the top face, the reflection boundary is at 3 pi/4 (45 degrees from +z) and
    // the incident boundary at 5 pi/4 (135 degrees). Kouyoumjian and Pathak's soft and hard fields each carry the
    // reflected wave and both reflection-boundary terms; their mean is what the operator keeps.
    const internal::UtdEdge edge = MakeRightAngleWedge();
    static constexpr math::Vector3d SOURCE_WORLD{-0.5, 0, 0.5};
    constexpr float64 RHO_WORLD = 0.5;
    const float64 reflectionBoundary = math::kPi - WEDGE_SOURCE_ANGLE;
    const float64 incidentBoundary = math::kPi + WEDGE_SOURCE_ANGLE;
    const auto evaluateOperator = [&edge](float64 angle) {
        const internal::UtdEdgeField diffracted =
            internal::EvaluateUtdEdgeField(edge,
                                           SOURCE_WORLD,
                                           MakeEdgeArcDirection(angle) * RHO_WORLD,
                                           DESIGN_WAVELENGTH_WORLD);
        REQUIRE(diffracted.IsDiffracting == true);
        return WaveField{MeasureIncidentBallistic(WEDGE_SOURCE_ANGLE, angle) + diffracted.Field.Real,
                         diffracted.Field.Imaginary};
    };
    constexpr usize RECEIVER_COUNT = 40;
    for (usize index = 0; index < RECEIVER_COUNT; ++index)
    {
        const float64 angle =
            (static_cast<float64>(index) + 0.5) * RIGHT_ANGLE_WEDGE_INDEX * math::kPi / RECEIVER_COUNT;
        const ConductingFields reference =
            wave_test::EvaluateKouyoumjianPathakWedge(MakePointSourceWedgeObservation(SOURCE_WORLD, RHO_WORLD, angle));
        const WaveField actual = evaluateOperator(angle);
        CAPTURE(angle, actual.Real, actual.Imaginary);
        CHECK(MeasureFieldDistance(actual, AverageConductingFields(reference)) < IDENTITY_TOLERANCE);
    }
    // Both transitions: each conductor's field is continuous where its reflected or incident wave appears, and so is
    // the operator. On the reflection boundary each conductor's reflection term supplies half its reflected wave, so
    // the individual conductors differ from the operator by half that wave (r / (2 r_image), 0.36 here), which this
    // scalar operator does not carry.
    constexpr float64 REFLECTED_WAVE_MINIMUM = 0.3;
    for (const float64 boundary : StaticArray<float64, 2>{{reflectionBoundary, incidentBoundary}})
    {
        const float64 before = boundary - TRANSITION_OFFSET_RADIANS;
        const float64 after = boundary + TRANSITION_OFFSET_RADIANS;
        const ConductingFields referenceBefore =
            wave_test::EvaluateKouyoumjianPathakWedge(MakePointSourceWedgeObservation(SOURCE_WORLD, RHO_WORLD, before));
        const ConductingFields referenceAfter =
            wave_test::EvaluateKouyoumjianPathakWedge(MakePointSourceWedgeObservation(SOURCE_WORLD, RHO_WORLD, after));
        const WaveField operatorBefore = evaluateOperator(before);
        const WaveField operatorAfter = evaluateOperator(after);
        CAPTURE(boundary);
        CHECK(MeasureFieldDistance(referenceBefore.Soft, referenceAfter.Soft) < TRANSITION_TOLERANCE_FIELD);
        CHECK(MeasureFieldDistance(referenceBefore.Hard, referenceAfter.Hard) < TRANSITION_TOLERANCE_FIELD);
        CHECK(MeasureFieldDistance(operatorBefore, operatorAfter) < TRANSITION_TOLERANCE_FIELD);
        CHECK(MeasureFieldDistance(operatorBefore, AverageConductingFields(referenceBefore)) < IDENTITY_TOLERANCE);
        CHECK(MeasureFieldDistance(operatorAfter, AverageConductingFields(referenceAfter)) < IDENTITY_TOLERANCE);
        if (boundary == reflectionBoundary)
        {
            CHECK(MeasureFieldDistance(operatorBefore, referenceBefore.Soft) > REFLECTED_WAVE_MINIMUM);
            CHECK(MeasureFieldDistance(operatorBefore, referenceBefore.Hard) > REFLECTED_WAVE_MINIMUM);
        }
    }
}

TEST_CASE("A UTD right-angle wedge converges to the exact conducting-wedge series",
          "[renderer][wave-utd][wave-analytic]")
{
    // A unit plane wave from the fixture source's direction (pi/4 from the top face) on the right-angle wedge, against
    // the wedge's exact eigenfunction series. UTD is the series' high-frequency asymptote, so the difference shrinks as
    // the receivers recede from the edge. The bounds hold the measured maxima (4.3e-4, 2.1e-4 and 9.7e-5 on an Apple
    // M5; the CPU oracle is binary64, so other hosts agree) with about 40% margin.
    const internal::UtdEdge edge = MakeRightAngleWedge();
    const math::Vector3d propagationWorld = MakeEdgeArcDirection(WEDGE_SOURCE_ANGLE) * -1.0;
    struct Radius final
    {
        float64 Wavelengths = 0;
        float64 Tolerance = 0;
    };
    constexpr usize RADIUS_COUNT = 3;
    const StaticArray<Radius, RADIUS_COUNT> radii{{
        { .Wavelengths = 5, .Tolerance = 6e-4 },
        { .Wavelengths = 10, .Tolerance = 3e-4 },
        { .Wavelengths = 20, .Tolerance = 1.5e-4 },
    }};
    constexpr usize RECEIVER_COUNT = 36;
    float64 previousLargest = 1;
    for (const Radius& radius : radii)
    {
        const float64 rhoWorld = radius.Wavelengths * DESIGN_WAVELENGTH_WORLD;
        const float64 distanceWavenumber = GetDesignWavenumber() * rhoWorld;
        const wave_test::ConductingWedgeSeries series =
            wave_test::MakeConductingWedgeSeries(RIGHT_ANGLE_WEDGE_INDEX, distanceWavenumber);
        REQUIRE(series.TermCount < wave_test::WEDGE_SERIES_MAX_TERMS);
        float64 largest = 0;
        for (usize index = 0; index < RECEIVER_COUNT; ++index)
        {
            const float64 angle =
                (static_cast<float64>(index) + 0.5) * RIGHT_ANGLE_WEDGE_INDEX * math::kPi / RECEIVER_COUNT;
            const WaveField actual = EvaluateOperatorPlaneWave(edge,
                                                               propagationWorld,
                                                               MakeEdgeArcDirection(angle) * rhoWorld,
                                                               MeasureIncidentBallistic(WEDGE_SOURCE_ANGLE, angle));
            const WaveField exact =
                AverageConductingFields(wave_test::EvaluateConductingWedgeSeries(series, WEDGE_SOURCE_ANGLE, angle));
            largest = math::Max(largest, MeasureFieldDistance(actual, exact));
            if (radius.Wavelengths == 10)
            {
                // The plane-wave operator is also the Kouyoumjian-Pathak polarization mean.
                const ConductingFields utd = wave_test::EvaluateKouyoumjianPathakWedge(
                    wave_test::MakePlaneWaveWedgeObservation(RIGHT_ANGLE_WEDGE_INDEX,
                                                             WEDGE_SOURCE_ANGLE,
                                                             angle,
                                                             distanceWavenumber));
                CHECK(MeasureFieldDistance(actual, AverageConductingFields(utd)) < IDENTITY_TOLERANCE);
            }
        }
        CAPTURE(radius.Wavelengths, largest);
        CHECK(largest < radius.Tolerance);
        CHECK(largest < previousLargest);
        previousLargest = largest;
    }
    // The series itself: for n = 2 its polarization mean is Sommerfeld's incident-wave term.
    constexpr float64 SERIES_TOLERANCE = 1e-6;
    constexpr usize HALF_PLANE_RECEIVERS = 12;
    const float64 halfPlaneWavenumber = GetDesignWavenumber() * 10 * DESIGN_WAVELENGTH_WORLD;
    const wave_test::ConductingWedgeSeries halfPlane =
        wave_test::MakeConductingWedgeSeries(HALF_PLANE_INDEX, halfPlaneWavenumber);
    for (usize index = 0; index < HALF_PLANE_RECEIVERS; ++index)
    {
        const float64 angle = (static_cast<float64>(index) + 0.5) * 2 * math::kPi / HALF_PLANE_RECEIVERS;
        const ConductingFields exact = wave_test::EvaluateConductingWedgeSeries(halfPlane, WEDGE_SOURCE_ANGLE, angle);
        const ConductingFields sommerfeld =
            wave_test::EvaluateSommerfeldHalfPlane(WEDGE_SOURCE_ANGLE, angle, halfPlaneWavenumber);
        CAPTURE(angle);
        CHECK(MeasureFieldDistance(exact.Soft, sommerfeld.Soft) < SERIES_TOLERANCE);
        CHECK(MeasureFieldDistance(exact.Hard, sommerfeld.Hard) < SERIES_TOLERANCE);
    }
}

TEST_CASE("A UTD wedge lit on both faces from both ends omits its smooth incident terms",
          "[renderer][wave-utd][wave-analytic]")
{
    // Declared limitation: an edge diffracts only as a silhouette from the source or the receiver. With the plane wave
    // from 3 pi/4 and receivers between pi/2 and pi, both faces of the right-angle wedge are front-facing from both
    // ends and no shadow boundary is near. The operator returns the ballistic field alone, where the conducting wedge's
    // mean differs by its smooth incident terms (0.021 at 10 wavelengths).
    const internal::UtdEdge edge = MakeRightAngleWedge();
    constexpr float64 SOURCE_ANGLE = 3 * math::kPi / 4;
    constexpr float64 RHO_WORLD = 10 * DESIGN_WAVELENGTH_WORLD;
    constexpr float64 OMITTED_MAXIMUM = 0.025;
    constexpr float64 OMITTED_MINIMUM = 0.01;
    constexpr usize RECEIVER_COUNT = 8;
    const float64 distanceWavenumber = GetDesignWavenumber() * RHO_WORLD;
    float64 largestOmitted = 0;
    for (usize index = 0; index < RECEIVER_COUNT; ++index)
    {
        const float64 angle = math::kPi / 2 + (static_cast<float64>(index) + 0.5) * math::kPi / (2 * RECEIVER_COUNT);
        const internal::UtdEdgeField diffracted =
            internal::EvaluateUtdPlaneWaveEdgeField(edge,
                                                    { .PropagationWorld = MakeEdgeArcDirection(SOURCE_ANGLE) * -1.0 },
                                                    MakeEdgeArcDirection(angle) * RHO_WORLD,
                                                    DESIGN_WAVELENGTH_WORLD);
        CHECK(diffracted.IsDiffracting == false);
        const WaveField mean = AverageConductingFields(
            wave_test::EvaluateKouyoumjianPathakWedge(wave_test::MakePlaneWaveWedgeObservation(RIGHT_ANGLE_WEDGE_INDEX,
                                                                                               SOURCE_ANGLE,
                                                                                               angle,
                                                                                               distanceWavenumber)));
        largestOmitted = math::Max(largestOmitted, MeasureFieldDistance({1, 0}, mean));
    }
    CAPTURE(largestOmitted);
    CHECK(largestOmitted < OMITTED_MAXIMUM);
    CHECK(largestOmitted > OMITTED_MINIMUM);
}

// Conducting edges ("Conducting edges" in polarimetric-wave-tracing.md): with UtdEdge::IsConducting, an edge carries
// Kouyoumjian and Pathak's reflection shadow-boundary terms as ReflectionField, so its soft (Dirichlet) field is
// Field - ReflectionField and its hard (Neumann) field Field + ReflectionField. The operator carries no reflected
// geometric-optics wave (path tracing reflects off the conducting faces), so the references below add that wave back,
// and the terms taper to zero over a window about the reflection boundary where the reflected wave appears.
namespace
{
/// Radians about the edge either side of a reflection boundary where the taper changes the reflection terms by more
/// than the identity tolerance: its factor exp(-X) is below 1e-12 outside, as X grows with k L times the squared
/// angle.
constexpr float64 REFLECTION_TAPER_WINDOW_RADIANS = 0.4;

struct PolarizedEdgeFields final
{
    WaveField Soft{};
    WaveField Hard{};
};
/// Soft and hard fields of a conducting edge's diffracted contribution plus the ballistic field.
PolarizedEdgeFields MakePolarizedEdgeFields(const internal::UtdEdgeField& diffracted, float64 ballistic)
{
    return
    {
        .Soft = {ballistic + diffracted.Field.Real - diffracted.ReflectionField.Real,
                 diffracted.Field.Imaginary - diffracted.ReflectionField.Imaginary},
        .Hard = {ballistic + diffracted.Field.Real + diffracted.ReflectionField.Real,
                 diffracted.Field.Imaginary + diffracted.ReflectionField.Imaginary},
    };
}
/// The reference fields without the reflected geometric-optics waves that the observation says exist.
ConductingFields RemoveReflectedWaves(ConductingFields fields, const ConductingWedgeObservation& observation)
{
    const float64 sum = observation.ReceiverAngle + observation.SourceAngle;
    const auto removeReflection = [&fields](WaveField reflection) {
        fields.Soft = {fields.Soft.Real + reflection.Real, fields.Soft.Imaginary + reflection.Imaginary};
        fields.Hard = {fields.Hard.Real - reflection.Real, fields.Hard.Imaginary - reflection.Imaginary};
    };
    if (sum < math::kPi)
    {
        removeReflection(observation.FirstFaceReflection);
    }
    if (sum > (2 * observation.WedgeIndex - 1) * math::kPi)
    {
        removeReflection(observation.SecondFaceReflection);
    }
    return fields;
}
} // namespace

TEST_CASE("A conducting UTD right-angle wedge diffracts Kouyoumjian and Pathak's soft and hard fields",
          "[renderer][wave-utd][wave-analytic][wave-conducting]")
{
    // The right-angle-wedge fixture's point source and receivers on an arc of 0.5 m, as in the absorbing comparison
    // above. Outside the taper window each polarization is Kouyoumjian and Pathak's field without its reflected wave;
    // the mean of the two is the absorbing operator bit for bit.
    internal::UtdEdge edge = MakeRightAngleWedge();
    static constexpr math::Vector3d SOURCE_WORLD{-0.5, 0, 0.5};
    constexpr float64 RHO_WORLD = 0.5;
    const float64 reflectionBoundary = math::kPi - WEDGE_SOURCE_ANGLE;
    const auto evaluate = [&edge](float64 angle, bool isConducting) {
        edge.IsConducting = isConducting;
        const internal::UtdEdgeField diffracted =
            internal::EvaluateUtdEdgeField(edge,
                                           SOURCE_WORLD,
                                           MakeEdgeArcDirection(angle) * RHO_WORLD,
                                           DESIGN_WAVELENGTH_WORLD);
        REQUIRE(diffracted.IsDiffracting == true);
        return diffracted;
    };
    constexpr usize RECEIVER_COUNT = 40;
    usize comparedCount = 0;
    for (usize index = 0; index < RECEIVER_COUNT; ++index)
    {
        const float64 angle =
            (static_cast<float64>(index) + 0.5) * RIGHT_ANGLE_WEDGE_INDEX * math::kPi / RECEIVER_COUNT;
        const internal::UtdEdgeField absorbing = evaluate(angle, false);
        const internal::UtdEdgeField conducting = evaluate(angle, true);
        CAPTURE(angle);
        CHECK(absorbing.ReflectionField.Real == 0);
        CHECK(absorbing.ReflectionField.Imaginary == 0);
        CHECK(conducting.Field.Real == absorbing.Field.Real);
        CHECK(conducting.Field.Imaginary == absorbing.Field.Imaginary);
        if (math::Abs(angle - reflectionBoundary) < REFLECTION_TAPER_WINDOW_RADIANS)
        {
            continue;
        }
        const ConductingWedgeObservation observation = MakePointSourceWedgeObservation(SOURCE_WORLD, RHO_WORLD, angle);
        const ConductingFields expected =
            RemoveReflectedWaves(wave_test::EvaluateKouyoumjianPathakWedge(observation), observation);
        const PolarizedEdgeFields actual =
            MakePolarizedEdgeFields(conducting, MeasureIncidentBallistic(WEDGE_SOURCE_ANGLE, angle));
        CAPTURE(actual.Soft.Real, actual.Soft.Imaginary, actual.Hard.Real, actual.Hard.Imaginary);
        CHECK(MeasureFieldDistance(actual.Soft, expected.Soft) < IDENTITY_TOLERANCE);
        CHECK(MeasureFieldDistance(actual.Hard, expected.Hard) < IDENTITY_TOLERANCE);
        // The polarizations differ: the comparison would pass for the absorbing edge otherwise.
        CHECK(MeasureFieldDistance(actual.Soft, actual.Hard) > TRANSITION_TOLERANCE_FIELD);
        ++comparedCount;
    }
    CHECK(comparedCount > RECEIVER_COUNT / 2);
    // On the reflection boundary the reference's reflection terms supply half the reflected wave, which jumps with it.
    // The tapered terms instead vanish there, so each polarization is continuous and meets the absorbing field.
    constexpr float64 BOUNDARY_REFLECTION_MAXIMUM = 1e-5;
    const internal::UtdEdgeField before = evaluate(reflectionBoundary - TRANSITION_OFFSET_RADIANS, true);
    const internal::UtdEdgeField after = evaluate(reflectionBoundary + TRANSITION_OFFSET_RADIANS, true);
    const PolarizedEdgeFields fieldsBefore = MakePolarizedEdgeFields(before, 1);
    const PolarizedEdgeFields fieldsAfter = MakePolarizedEdgeFields(after, 1);
    CHECK(MeasureFieldDistance(fieldsBefore.Soft, fieldsAfter.Soft) < TRANSITION_TOLERANCE_FIELD);
    CHECK(MeasureFieldDistance(fieldsBefore.Hard, fieldsAfter.Hard) < TRANSITION_TOLERANCE_FIELD);
    CHECK(MeasurePower(before.ReflectionField) < BOUNDARY_REFLECTION_MAXIMUM);
    CHECK(MeasurePower(after.ReflectionField) < BOUNDARY_REFLECTION_MAXIMUM);
}

TEST_CASE("A conducting UTD half-plane equals Sommerfeld's soft and hard solutions",
          "[renderer][wave-utd][wave-analytic][wave-conducting]")
{
    // Plane waves on the knife edge's half-plane, as in the absorbing comparison, with receivers at 100 wavelengths so
    // that the taper window stays narrow. For n = 2 the reflection terms are Sommerfeld's reflected-wave term exactly,
    // so outside the window each polarization equals the exact solution without its reflected wave.
    internal::UtdEdge edge = MakeScreenEdge(0, {-1, 0, 0});
    edge.IsConducting = true;
    constexpr float64 RHO_WORLD = 100 * DESIGN_WAVELENGTH_WORLD;
    constexpr usize RECEIVER_COUNT = 48;
    struct Incidence final
    {
        float64 SourceAngle = 0;
        float64 EdgeAngle = 0;
    };
    constexpr usize INCIDENCE_COUNT = 3;
    const StaticArray<Incidence, INCIDENCE_COUNT> incidences{{
        { .SourceAngle = math::kPi / 2, .EdgeAngle = math::kPi / 2 },
        { .SourceAngle = math::kPi / 3, .EdgeAngle = math::kPi / 2 },
        { .SourceAngle = math::kPi / 2, .EdgeAngle = math::kPi / 3 },
    }};
    for (const Incidence& incidence : incidences)
    {
        const math::Vector3d towardSourceWorld =
            MakeEdgeArcDirection(incidence.SourceAngle) * math::Sin(incidence.EdgeAngle) +
            math::Vector3d{0, -math::Cos(incidence.EdgeAngle), 0};
        const float64 distanceWavenumber = GetDesignWavenumber() * RHO_WORLD * math::Sin(incidence.EdgeAngle);
        const float64 reflectionBoundary = math::kPi - incidence.SourceAngle;
        for (usize index = 0; index < RECEIVER_COUNT; ++index)
        {
            const float64 angle = (static_cast<float64>(index) + 0.5) * 2 * math::kPi / RECEIVER_COUNT;
            if (math::Abs(angle - reflectionBoundary) < REFLECTION_TAPER_WINDOW_RADIANS)
            {
                continue;
            }
            const internal::UtdEdgeField diffracted =
                internal::EvaluateUtdPlaneWaveEdgeField(edge,
                                                        { .PropagationWorld = towardSourceWorld * -1.0 },
                                                        MakeEdgeArcDirection(angle) * RHO_WORLD,
                                                        DESIGN_WAVELENGTH_WORLD);
            const PolarizedEdgeFields actual =
                MakePolarizedEdgeFields(diffracted, MeasureIncidentBallistic(incidence.SourceAngle, angle));
            const ConductingFields expected = RemoveReflectedWaves(
                wave_test::EvaluateSommerfeldHalfPlane(incidence.SourceAngle, angle, distanceWavenumber),
                wave_test::MakePlaneWaveWedgeObservation(HALF_PLANE_INDEX,
                                                         incidence.SourceAngle,
                                                         angle,
                                                         distanceWavenumber));
            CAPTURE(incidence.SourceAngle, incidence.EdgeAngle, angle);
            CHECK(MeasureFieldDistance(actual.Soft, expected.Soft) < IDENTITY_TOLERANCE);
            CHECK(MeasureFieldDistance(actual.Hard, expected.Hard) < IDENTITY_TOLERANCE);
        }
    }
}

TEST_CASE("A conducting knife-edge scene diffracts each polarization like Sommerfeld's half-plane",
          "[renderer][wave-utd][wave-analytic][wave-distant][wave-conducting]")
{
    // The knife-edge fixture under a unit plane wave along -z, with conductor and diffuse screens. Receivers lie behind
    // the screen, where no reflected wave exists, so the conducting connection's Jones matrix takes Sommerfeld's soft
    // field for light polarized along the edge (+y) and the hard field across it; the diffuse screen keeps the
    // absorbing operator's field bit for bit, with no anisotropy.
    for (const bool isConductor : StaticArray<bool, 2>{{true, false}})
    {
        internal::ReferenceSurfaceData surface;
        surface.Bsdf.Scattering.Model = isConductor == true ? ludus::content::scene_format::MaterialModel::Conductor
                                                            : ludus::content::scene_format::MaterialModel::Diffuse;
        internal::ReferenceSceneData scene;
        AddScreenRectangle(scene, -2, 0);
        REQUIRE(scene.Instances.TryResize(1) == true);
        scene.InstanceCount = 1;
        scene.Instances[0].Surface = &surface;
        scene.Instances[0].TriangleCount = scene.Triangles.GetSize();
        REQUIRE(internal::BuildReferenceBvh(scene) == rhi::RasterStatus::Ready);
        constexpr float64 HALF_WIDTH_WORLD = 0.1;
        constexpr int32 HALF_STEPS = 10;
        for (int32 step = -HALF_STEPS; step <= HALF_STEPS; ++step)
        {
            if (step == 0)
            {
                continue;
            }
            const float64 receiverX = HALF_WIDTH_WORLD * static_cast<float64>(step) / HALF_STEPS;
            const math::Vector3d receiverWorld{receiverX, 0, RECEIVER_PLANE_WORLD};
            internal::WaveConnectionChain chain;
            REQUIRE(internal::TryMakeDistantWaveConnectionChain(scene,
                                                                receiverWorld,
                                                                {0, 0, 1},
                                                                DESIGN_WAVELENGTH_WORLD,
                                                                chain) == true);
            WaveField scalar;
            REQUIRE(internal::EvaluateUtdChainConnection(scene, chain, DESIGN_WAVELENGTH_WORLD, scalar) ==
                    rhi::RasterStatus::Ready);
            internal::WavePolarizedField polarized;
            REQUIRE(internal::EvaluateUtdConductingChainConnection(scene,
                                                                   chain,
                                                                   DESIGN_WAVELENGTH_WORLD,
                                                                   false,
                                                                   polarized) == rhi::RasterStatus::Ready);
            CAPTURE(isConductor, receiverX);
            CHECK(polarized.Field.Real == scalar.Real);
            CHECK(polarized.Field.Imaginary == scalar.Imaginary);
            if (isConductor == false)
            {
                CHECK(internal::IsWaveJonesIsotropic(polarized.Anisotropy) == true);
                continue;
            }
            // The edge tangent's angle theta in the first leg's frame: a polarization at theta sees the diagonal entry
            // Field + Linear cos(2 theta) + Diagonal sin(2 theta), and the perpendicular one the opposite sign.
            const math::Vector3d axisYWorld = math::Cross(polarized.DirectionWorld, polarized.AxisXWorld);
            const math::Vector3d tangentWorld{0, 1, 0};
            const float64 cosine = math::Dot(tangentWorld, polarized.AxisXWorld);
            const float64 sine = math::Dot(tangentWorld, axisYWorld);
            const float64 cosineDouble = cosine * cosine - sine * sine;
            const float64 sineDouble = 2 * sine * cosine;
            const internal::WaveJonesAnisotropy& anisotropy = polarized.Anisotropy;
            const WaveField orientation{anisotropy.Linear.Real * cosineDouble + anisotropy.Diagonal.Real * sineDouble,
                                        anisotropy.Linear.Imaginary * cosineDouble +
                                            anisotropy.Diagonal.Imaginary * sineDouble};
            const WaveField alongEdge = AddFields(polarized.Field, orientation);
            const WaveField acrossEdge{polarized.Field.Real - orientation.Real,
                                       polarized.Field.Imaginary - orientation.Imaginary};
            const float64 rho = math::Sqrt(math::Dot(receiverWorld, receiverWorld));
            float64 angle = math::Atan2(RECEIVER_PLANE_WORLD, -receiverX);
            angle = angle < 0 ? angle + 2 * math::kPi : angle;
            const ConductingFields expected =
                wave_test::EvaluateSommerfeldHalfPlane(math::kPi / 2, angle, GetDesignWavenumber() * rho);
            CAPTURE(alongEdge.Real, alongEdge.Imaginary, acrossEdge.Real, acrossEdge.Imaginary);
            CHECK(MeasureFieldDistance(alongEdge, expected.Soft) < IDENTITY_TOLERANCE);
            CHECK(MeasureFieldDistance(acrossEdge, expected.Hard) < IDENTITY_TOLERANCE);
            // An edge-fixed frame: the off-diagonal entries vanish in it, and the matrix keeps no rotation.
            const WaveField offDiagonal{anisotropy.Diagonal.Real * cosineDouble - anisotropy.Linear.Real * sineDouble,
                                        anisotropy.Diagonal.Imaginary * cosineDouble -
                                            anisotropy.Linear.Imaginary * sineDouble};
            CHECK(MeasurePower(offDiagonal) < IDENTITY_TOLERANCE * IDENTITY_TOLERANCE);
            CHECK(MeasurePower(anisotropy.Rotation) == 0);
        }
    }
}
