#include "../src/internal/wave_connection.h"
#include "../src/internal/wave_edge_diffraction.h"
#include "wave_fresnel_reference.h"
#include "wave_knife_edge_reference.h"
#include <catch2/catch_test_macros.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

// Analytic checks of the multiple-edge UTD operator (issue #2579) against the paraxial multiple knife-edge integrals of
// wave_knife_edge_reference.h. The screens are absorbing half-planes across the axis z; every check is paraxial (edge
// angles below 0.03 rad) so that the reference's Fresnel approximation is accurate far below the tolerances, which
// therefore measure the cascade's own error.
namespace
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace internal = ludus::graphics::renderer::internal;
namespace rhi = ludus::graphics::rhi;
using ludus::graphics::renderer::WaveField;

constexpr float64 WAVELENGTH_WORLD = 2.5e-5;
/// Screens one metre apart from the source at the origin; the receiver plane follows the last screen at the same pitch.
constexpr float64 SCREEN_PITCH_WORLD = 1;
/// Edge height of the equal-height screens: Fresnel number 2.5 for each edge of the axial chain, inside the envelope
/// cone of the axial connection (whose radius is 3 sqrt(L / k) (1 + z / L), so its edges' Fresnel numbers stay below
/// about 2.8 at this geometry).
constexpr float32 EDGE_HEIGHT_WORLD = 0.0125F;
/// Half extent of every screen across x and below its edge: far outside the envelope.
constexpr float32 SCREEN_EXTENT_WORLD = 1;
/// Agreement of the composed scene field with the operator's own terms: both evaluate the same float64 arithmetic.
constexpr float64 COMPOSITION_TOLERANCE = 1e-12;

WaveField AddFields(WaveField first, WaveField second)
{
    return {first.Real + second.Real, first.Imaginary + second.Imaginary};
}
float64 MeasurePower(WaveField field)
{
    return field.Real * field.Real + field.Imaginary * field.Imaginary;
}
/// |actual - expected| / |expected|.
float64 MeasureRelativeError(WaveField actual, WaveField expected)
{
    const WaveField difference{actual.Real - expected.Real, actual.Imaginary - expected.Imaginary};
    return math::Sqrt(MeasurePower(difference) / MeasurePower(expected));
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
/// An absorbing screen at depth z that covers heights y below edgeHeightWorld, as two triangles sharing a flat
/// diagonal; its straight top edge runs along x.
void AddKnifeEdgeScreen(internal::ReferenceSceneData& inoutScene, float32 depthWorld, float32 edgeHeightWorld)
{
    AddTriangle(inoutScene,
                {-SCREEN_EXTENT_WORLD, -SCREEN_EXTENT_WORLD, depthWorld},
                {SCREEN_EXTENT_WORLD, -SCREEN_EXTENT_WORLD, depthWorld},
                {SCREEN_EXTENT_WORLD, edgeHeightWorld, depthWorld});
    AddTriangle(inoutScene,
                {-SCREEN_EXTENT_WORLD, -SCREEN_EXTENT_WORLD, depthWorld},
                {SCREEN_EXTENT_WORLD, edgeHeightWorld, depthWorld},
                {-SCREEN_EXTENT_WORLD, edgeHeightWorld, depthWorld});
}
/// A synthetic knife edge along x at height h and depth z, whose half-plane extends towards -y.
internal::UtdEdge MakeKnifeEdge(float64 depthWorld, float64 heightWorld)
{
    internal::UtdEdge edge;
    edge.BeginWorld = {-static_cast<float64>(SCREEN_EXTENT_WORLD), heightWorld, depthWorld};
    edge.EndWorld = {static_cast<float64>(SCREEN_EXTENT_WORLD), heightWorld, depthWorld};
    edge.FaceDirectionsWorld[0] = {0, -1, 0};
    edge.FaceCount = 1;
    return edge;
}
/// Screens at depths 1, 2, ... with the given edge heights, and the receiver one pitch past the last.
struct KnifeEdgeScene final
{
    internal::ReferenceSceneData Scene;
    wave_test::KnifeEdgeSeries Series;
};
void BuildKnifeEdgeScene(const StaticArray<float32, wave_test::KNIFE_EDGE_MAX_SCREENS>& heightsWorld,
                         uint32 count,
                         KnifeEdgeScene& outScene)
{
    outScene.Series.Count = count;
    for (uint32 index = 0; index < count; ++index)
    {
        AddKnifeEdgeScreen(outScene.Scene, static_cast<float32>(index + 1), heightsWorld[index]);
        outScene.Series.Screens[index] =
        {
            .DistanceWorld = SCREEN_PITCH_WORLD,
            .EdgeHeightWorld = static_cast<float64>(heightsWorld[index]),
        };
    }
    outScene.Series.ReceiverDistanceWorld = SCREEN_PITCH_WORLD;
    REQUIRE(internal::BuildReferenceBvh(outScene.Scene) == rhi::RasterStatus::Ready);
}
math::Vector3d GetReceiverWorld(uint32 screenCount, float64 heightWorld)
{
    return {0, heightWorld, static_cast<float64>(screenCount + 1) * SCREEN_PITCH_WORLD};
}
/// The point-source connection from the origin to the receiver at `heightWorld`.
rhi::RasterStatus EvaluateSceneField(const internal::ReferenceSceneData& scene,
                                     uint32 screenCount,
                                     float64 heightWorld,
                                     bool isMultipleEdge,
                                     WaveField& outField)
{
    const math::Vector3d receiverWorld = GetReceiverWorld(screenCount, heightWorld);
    const float64 distanceWorld = math::Sqrt(math::Dot(receiverWorld, receiverWorld));
    const math::Vector3d directionWorld = receiverWorld * (1 / distanceWorld);
    if (isMultipleEdge == true)
    {
        return internal::EvaluateUtdMultipleEdgeConnectionToReceiver(scene,
                                                                     {},
                                                                     receiverWorld,
                                                                     directionWorld,
                                                                     distanceWorld,
                                                                     WAVELENGTH_WORLD,
                                                                     outField);
    }
    return internal::EvaluateUtdConnectionToReceiver(scene,
                                                     {},
                                                     receiverWorld,
                                                     directionWorld,
                                                     distanceWorld,
                                                     WAVELENGTH_WORLD,
                                                     outField);
}
} // namespace

TEST_CASE("The multiple knife-edge reference reduces to Fresnel's single edge", "[renderer][wave-utd-multiple]")
{
    // One screen, and a second screen far below the beam, both give the single knife-edge Fresnel field. The lowered
    // screen's half-line is its whole line minus a small rotated integral, which costs a little quadrature accuracy.
    constexpr float64 REFERENCE_TOLERANCE = 2e-5;
    constexpr float64 LOWERED_TOLERANCE = 3e-4;
    constexpr float64 LOWERED_EDGE_WORLD = -0.2;
    for (const float64 receiverHeightWorld : StaticArray<float64, 3>{{-0.02, 0.0, 0.03}})
    {
        CAPTURE(receiverHeightWorld);
        wave_test::KnifeEdgeSeries single;
        single.Count = 1;
        single.Screens[0] = { .DistanceWorld = SCREEN_PITCH_WORLD, .EdgeHeightWorld = 0.01 };
        single.ReceiverDistanceWorld = SCREEN_PITCH_WORLD;
        single.ReceiverHeightWorld = receiverHeightWorld;
        // Fresnel number of the edge above the straight line, which crosses the screen at half the receiver height.
        const float64 v = (0.01 - receiverHeightWorld * 0.5) *
                          math::Sqrt(2 * (2 * SCREEN_PITCH_WORLD) / (WAVELENGTH_WORLD * SCREEN_PITCH_WORLD));
        const WaveField expected = wave_test::EvaluateFresnelEdge(v);
        const WaveField actual = wave_test::EvaluateKnifeEdgeSeries(single, WAVELENGTH_WORLD);
        CHECK(MeasureRelativeError(actual, expected) < REFERENCE_TOLERANCE);
        wave_test::KnifeEdgeSeries lowered;
        lowered.Count = 2;
        lowered.Screens[0] = { .DistanceWorld = SCREEN_PITCH_WORLD * 0.5, .EdgeHeightWorld = LOWERED_EDGE_WORLD };
        lowered.Screens[1] = { .DistanceWorld = SCREEN_PITCH_WORLD * 0.5, .EdgeHeightWorld = 0.01 };
        lowered.ReceiverDistanceWorld = SCREEN_PITCH_WORLD;
        lowered.ReceiverHeightWorld = receiverHeightWorld;
        CHECK(MeasureRelativeError(wave_test::EvaluateKnifeEdgeSeries(lowered, WAVELENGTH_WORLD), expected) <
              LOWERED_TOLERANCE);
    }
}

TEST_CASE("A two-edge UTD chain matches the double Fresnel integral in the double shadow",
          "[renderer][wave-utd-multiple]")
{
    // Receivers below both edges: each single-diffraction path is blocked by the other screen, so the whole field is
    // the double-diffraction term. With slope diffraction the cascade agrees within 0.5% at Fresnel number 2.5; the
    // higher edges reach 2.3%, most of it the reference's own paraxial phase error at their 0.02 rad angles.
    constexpr float64 CHAIN_TOLERANCE = 0.035;
    constexpr int32 HEIGHT_STEPS = 4;
    constexpr float64 HEIGHT_STEP_WORLD = 0.0025;
    for (const float64 edgeHeightWorld : StaticArray<float64, 2>{{0.0125, 0.02}})
    {
        internal::UtdEdgeSequence sequence;
        sequence.Count = 2;
        sequence.Edges[0] = MakeKnifeEdge(SCREEN_PITCH_WORLD, edgeHeightWorld);
        sequence.Edges[1] = MakeKnifeEdge(2 * SCREEN_PITCH_WORLD, edgeHeightWorld);
        for (int32 step = 0; step < HEIGHT_STEPS; ++step)
        {
            const float64 receiverHeightWorld = -static_cast<float64>(step) * HEIGHT_STEP_WORLD;
            CAPTURE(edgeHeightWorld, receiverHeightWorld);
            const internal::UtdEdgeChainField chain =
                internal::EvaluateUtdEdgeChainField(sequence,
                                                    {},
                                                    GetReceiverWorld(2, receiverHeightWorld),
                                                    WAVELENGTH_WORLD);
            REQUIRE(chain.IsDiffracting == true);
            // Keller's law at both edges: by symmetry the points lie on the edges at x = 0.
            CHECK(math::Abs(chain.PointsWorld[0].X) < COMPOSITION_TOLERANCE);
            CHECK(math::Abs(chain.PointsWorld[1].X) < COMPOSITION_TOLERANCE);
            wave_test::KnifeEdgeSeries series;
            series.Count = 2;
            series.Screens[0] = { .DistanceWorld = SCREEN_PITCH_WORLD, .EdgeHeightWorld = edgeHeightWorld };
            series.Screens[1] = { .DistanceWorld = SCREEN_PITCH_WORLD, .EdgeHeightWorld = edgeHeightWorld };
            series.ReceiverDistanceWorld = SCREEN_PITCH_WORLD;
            series.ReceiverHeightWorld = receiverHeightWorld;
            const WaveField expected = wave_test::EvaluateKnifeEdgeSeries(series, WAVELENGTH_WORLD);
            const float64 error = MeasureRelativeError(chain.Field, expected);
            CAPTURE(chain.Field.Real, chain.Field.Imaginary, expected.Real, expected.Imaginary, error);
            CHECK(error < CHAIN_TOLERANCE);
        }
    }
}

TEST_CASE("Double diffraction lights the double shadow that single diffraction leaves dark",
          "[renderer][wave-utd-multiple]")
{
    // Two equal screens: on the axis behind them, the ballistic ray and both single-diffraction paths are blocked.
    KnifeEdgeScene fixture;
    BuildKnifeEdgeScene({{EDGE_HEIGHT_WORLD, EDGE_HEIGHT_WORLD, 0}}, 2, fixture);
    WaveField single{1, 1};
    REQUIRE(EvaluateSceneField(fixture.Scene, 2, 0, false, single) == rhi::RasterStatus::Ready);
    CHECK(single.Real == 0);
    CHECK(single.Imaginary == 0);
    WaveField multiple;
    REQUIRE(EvaluateSceneField(fixture.Scene, 2, 0, true, multiple) == rhi::RasterStatus::Ready);
    fixture.Series.ReceiverHeightWorld = 0;
    const WaveField expected = wave_test::EvaluateKnifeEdgeSeries(fixture.Series, WAVELENGTH_WORLD);
    const float64 error = MeasureRelativeError(multiple, expected);
    CAPTURE(multiple.Real, multiple.Imaginary, expected.Real, expected.Imaginary, error);
    // The field is measurable: about 5e-5 of the unobstructed power, where single diffraction gives exactly zero. The
    // cascade with slope diffraction agrees within 0.25%; without it, the error would be 2.6%.
    constexpr float64 MINIMUM_POWER = 1e-5;
    constexpr float64 CHAIN_TOLERANCE = 0.005;
    CHECK(MeasurePower(multiple) > MINIMUM_POWER);
    CHECK(error < CHAIN_TOLERANCE);
}

TEST_CASE("A multiple-edge UTD scene behind two knife edges follows the double Fresnel integral",
          "[renderer][wave-utd-multiple]")
{
    // From the double shadow, through the region where only the first edge's single diffraction and the chain reach
    // the receiver, into the lit region; equal heights, and a low first edge whose diffracted ray to the second edge
    // stays clear of its transition region (Fresnel number 2.4).
    constexpr float64 FIELD_TOLERANCE = 0.02;
    constexpr float64 LOWEST_WORLD = 0;
    constexpr float64 HIGHEST_WORLD = 0.04;
    constexpr int32 STEPS = 36;
    for (const StaticArray<float32, wave_test::KNIFE_EDGE_MAX_SCREENS>& heights :
         StaticArray<StaticArray<float32, wave_test::KNIFE_EDGE_MAX_SCREENS>, 2>{
             {{{EDGE_HEIGHT_WORLD, EDGE_HEIGHT_WORLD, 0}}, {{0.002F, 0.016F, 0}}}})
    {
        KnifeEdgeScene fixture;
        BuildKnifeEdgeScene(heights, 2, fixture);
        float64 largestError = 0;
        for (int32 step = 0; step <= STEPS; ++step)
        {
            const float64 receiverHeightWorld =
                LOWEST_WORLD + (HIGHEST_WORLD - LOWEST_WORLD) * static_cast<float64>(step) / STEPS;
            CAPTURE(heights[0], heights[1], receiverHeightWorld);
            WaveField actual;
            REQUIRE(EvaluateSceneField(fixture.Scene, 2, receiverHeightWorld, true, actual) ==
                    rhi::RasterStatus::Ready);
            fixture.Series.ReceiverHeightWorld = receiverHeightWorld;
            const WaveField expected = wave_test::EvaluateKnifeEdgeSeries(fixture.Series, WAVELENGTH_WORLD);
            const float64 error = MeasureRelativeError(actual, expected);
            CAPTURE(actual.Real, actual.Imaginary, expected.Real, expected.Imaginary, error);
            CHECK(error < FIELD_TOLERANCE);
            largestError = math::Max(largestError, error);
            // The multiple-edge field is the single-edge field plus the chain's own terms.
            WaveField single;
            REQUIRE(EvaluateSceneField(fixture.Scene, 2, receiverHeightWorld, false, single) ==
                    rhi::RasterStatus::Ready);
            internal::UtdEdgeSequence sequence;
            sequence.Count = 2;
            sequence.Edges[0] = MakeKnifeEdge(SCREEN_PITCH_WORLD, static_cast<float64>(heights[0]));
            sequence.Edges[1] = MakeKnifeEdge(2 * SCREEN_PITCH_WORLD, static_cast<float64>(heights[1]));
            const internal::UtdEdgeChainField chain =
                internal::EvaluateUtdEdgeChainField(sequence,
                                                    {},
                                                    GetReceiverWorld(2, receiverHeightWorld),
                                                    WAVELENGTH_WORLD);
            const WaveField composed = AddFields(single, chain.IsDiffracting == true ? chain.Field : WaveField{});
            CHECK(math::Abs(composed.Real - actual.Real) < COMPOSITION_TOLERANCE);
            CHECK(math::Abs(composed.Imaginary - actual.Imaginary) < COMPOSITION_TOLERANCE);
        }
        UNSCOPED_INFO("largest relative field error " << largestError);
    }
}

TEST_CASE("A three-edge UTD chain matches the triple Fresnel integral", "[renderer][wave-utd-multiple]")
{
    // Three screens with a raised middle edge and the receiver on the axis: only the triple chain reaches it. Every
    // two-edge path is blocked by the remaining screen at Fresnel number 1.4 or more; equal heights would make the path
    // over the outer edges graze the middle one.
    constexpr float64 CHAIN_TOLERANCE = 0.03;
    KnifeEdgeScene fixture;
    BuildKnifeEdgeScene({{0.011F, 0.015F, 0.011F}}, 3, fixture);
    WaveField actual;
    REQUIRE(EvaluateSceneField(fixture.Scene, 3, 0, true, actual) == rhi::RasterStatus::Ready);
    fixture.Series.ReceiverHeightWorld = 0;
    const WaveField expected = wave_test::EvaluateKnifeEdgeSeries(fixture.Series, WAVELENGTH_WORLD);
    const float64 error = MeasureRelativeError(actual, expected);
    CAPTURE(actual.Real, actual.Imaginary, expected.Real, expected.Imaginary, error);
    CHECK(error < CHAIN_TOLERANCE);
    WaveField single;
    REQUIRE(EvaluateSceneField(fixture.Scene, 3, 0, false, single) == rhi::RasterStatus::Ready);
    CHECK(MeasurePower(single) == 0);
}

TEST_CASE("A plane-wave UTD chain matches the double Fresnel integral of a plane wave", "[renderer][wave-utd-multiple]")
{
    // The wave rises at the edges' height over the first pitch, as the point source's ray to the first edge does, so
    // that the second edge lies in the first edge's shadow at Fresnel number 3.5; a wave along the axis would put it
    // on the shadow boundary.
    constexpr float64 CHAIN_TOLERANCE = 0.015;
    constexpr float64 SLOPE = static_cast<float64>(EDGE_HEIGHT_WORLD) / SCREEN_PITCH_WORLD;
    internal::UtdEdgeSequence sequence;
    sequence.Count = 2;
    sequence.Edges[0] = MakeKnifeEdge(SCREEN_PITCH_WORLD, static_cast<float64>(EDGE_HEIGHT_WORLD));
    sequence.Edges[1] = MakeKnifeEdge(2 * SCREEN_PITCH_WORLD, static_cast<float64>(EDGE_HEIGHT_WORLD));
    const math::Vector3d propagationWorld = math::Vector3d{0, SLOPE, 1} * (1 / math::Sqrt(1 + SLOPE * SLOPE));
    const internal::UtdEdgeChainField chain =
        internal::EvaluateUtdPlaneWaveEdgeChainField(sequence,
                                                     { .PropagationWorld = propagationWorld },
                                                     GetReceiverWorld(2, 0),
                                                     WAVELENGTH_WORLD);
    REQUIRE(chain.IsDiffracting == true);
    wave_test::KnifeEdgeSeries series;
    series.Count = 2;
    series.IsPlaneWave = true;
    series.PlaneWaveSlope = SLOPE;
    series.Screens[0] = { .DistanceWorld = 0, .EdgeHeightWorld = static_cast<float64>(EDGE_HEIGHT_WORLD) };
    series.Screens[1] =
    {
        .DistanceWorld = SCREEN_PITCH_WORLD,
        .EdgeHeightWorld = static_cast<float64>(EDGE_HEIGHT_WORLD),
    };
    series.ReceiverDistanceWorld = SCREEN_PITCH_WORLD;
    const WaveField expected = wave_test::EvaluateKnifeEdgeSeries(series, WAVELENGTH_WORLD);
    const float64 error = MeasureRelativeError(chain.Field, expected);
    CAPTURE(chain.Field.Real, chain.Field.Imaginary, expected.Real, expected.Imaginary, error);
    CHECK(error < CHAIN_TOLERANCE);
}

TEST_CASE("A UTD chain whose second edge lies in the first edge's transition region keeps a bounded error",
          "[renderer][wave-utd-multiple]")
{
    // Declared limit (render-graph-authoring.md, "Multiple edge diffraction"): the cascade treats the wave that the
    // first edge diffracts as a ray field at the second edge. Here the second edge lies 1 mm above the source's ray
    // past the first edge (Fresnel number 0.4 of the first edge for that ray), so the source-to-second-edge ray is
    // nearly grazing and the chain stands in for its half-shadowed single diffraction. The error peaks near 10% where
    // that term dominates and is frozen here, not fixed.
    constexpr float64 OVERLAP_TOLERANCE = 0.12;
    constexpr float64 RECEIVER_WORLD = 0.02;
    KnifeEdgeScene fixture;
    BuildKnifeEdgeScene({{0.008F, 0.014F, 0}}, 2, fixture);
    WaveField actual;
    REQUIRE(EvaluateSceneField(fixture.Scene, 2, RECEIVER_WORLD, true, actual) == rhi::RasterStatus::Ready);
    fixture.Series.ReceiverHeightWorld = RECEIVER_WORLD;
    const WaveField expected = wave_test::EvaluateKnifeEdgeSeries(fixture.Series, WAVELENGTH_WORLD);
    const float64 error = MeasureRelativeError(actual, expected);
    CAPTURE(actual.Real, actual.Imaginary, expected.Real, expected.Imaginary, error);
    CHECK(error < OVERLAP_TOLERANCE);
}

TEST_CASE("Multiple-edge UTD keeps the one-edge field and reports its chain capacity", "[renderer][wave-utd-multiple]")
{
    SECTION("One screen: the single-edge field bit for bit")
    {
        KnifeEdgeScene fixture;
        BuildKnifeEdgeScene({{EDGE_HEIGHT_WORLD, 0, 0}}, 1, fixture);
        for (const float64 receiverHeightWorld : StaticArray<float64, 3>{{-0.01, 0.02, 0.05}})
        {
            WaveField single;
            WaveField multiple;
            REQUIRE(EvaluateSceneField(fixture.Scene, 1, receiverHeightWorld, false, single) ==
                    rhi::RasterStatus::Ready);
            REQUIRE(EvaluateSceneField(fixture.Scene, 1, receiverHeightWorld, true, multiple) ==
                    rhi::RasterStatus::Ready);
            CHECK(single.Real == multiple.Real);
            CHECK(single.Imaginary == multiple.Imaginary);
        }
    }
    SECTION("Four screens exceed three successive regions")
    {
        internal::ReferenceSceneData scene;
        constexpr uint32 SCREENS = 4;
        for (uint32 index = 0; index < SCREENS; ++index)
        {
            AddKnifeEdgeScreen(scene, static_cast<float32>(index + 1), EDGE_HEIGHT_WORLD);
        }
        REQUIRE(internal::BuildReferenceBvh(scene) == rhi::RasterStatus::Ready);
        WaveField field{1, 0};
        CHECK(EvaluateSceneField(scene, SCREENS, 0, true, field) == rhi::RasterStatus::CapacityExceeded);
        // Failure preserves the output; the single-edge operator still accepts the scene.
        CHECK(field.Real == 1);
        CHECK(EvaluateSceneField(scene, SCREENS, 0, false, field) == rhi::RasterStatus::Ready);
    }
    SECTION("Nine candidate edges exceed the candidate table")
    {
        // Three screens, each with three slits' worth of edges inside the envelope.
        internal::ReferenceSceneData scene;
        constexpr float32 SLAT_WORLD = 0.004F;
        constexpr uint32 SCREENS = 3;
        for (uint32 index = 0; index < SCREENS; ++index)
        {
            const float32 depthWorld = static_cast<float32>(index + 1);
            AddKnifeEdgeScreen(scene, depthWorld, -SLAT_WORLD);
            // A slat between two gaps adds its two horizontal edges.
            AddTriangle(scene, {-1, 0, depthWorld}, {1, 0, depthWorld}, {1, SLAT_WORLD, depthWorld});
            AddTriangle(scene, {-1, 0, depthWorld}, {1, SLAT_WORLD, depthWorld}, {-1, SLAT_WORLD, depthWorld});
        }
        REQUIRE(internal::BuildReferenceBvh(scene) == rhi::RasterStatus::Ready);
        WaveField field;
        CHECK(EvaluateSceneField(scene, SCREENS, 0, true, field) == rhi::RasterStatus::CapacityExceeded);
    }
}
