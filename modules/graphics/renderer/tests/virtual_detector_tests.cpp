// The virtual detector's CPU reference (issue 3689) against solutions that share no code with it: Sommerfeld's exact
// plane-wave half-plane, Macdonald's exact point-source half-plane, Fresnel-Kirchhoff slits and finite screens. Also
// its status for every scene that the model does not cover, its admission rules and its GPU record. No GPU is used.

#include "../src/internal/reference_data.h"
#include "../src/internal/render_graph_ray_scene.h"
#include "../src/internal/virtual_detector.h"
#include "virtual_detector_bench.h"
#include "wave_diffraction_reference.h"
#include "wave_half_plane_point_reference.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

#include <ludus/graphics/renderer/world_optics.hpp>

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <limits>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace testing = ludus::graphics::renderer::testing;
namespace rhi = ludus::graphics::rhi;
using renderer::AnalyticSurfaceKind;
using renderer::VirtualDetectorCell;
using renderer::VirtualDetectorStatus;
using renderer::WaveField;
using testing::DetectorBench;

namespace
{
/// The plane-wave field equals the exact solution up to its transition function's accuracy.
constexpr float64 EXACT_TOLERANCE = 1e-6;
/// A point source's error is at most this over kL (LUDUS_DETECTOR_MINIMUM_DISTANCE_WAVENUMBER states it).
constexpr float64 POINT_ERROR_SCALE = 0.012;
constexpr float64 QUARTER_POWER = 0.25;

math::Vector3d ToDouble(math::Vector3 value)
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
math::Vector3d Normalize(math::Vector3d value)
{
    return value * (1 / math::Sqrt(math::Dot(value, value)));
}
float64 MeasureDistance(WaveField first, WaveField second)
{
    const float64 real = first.Real - second.Real;
    const float64 imaginary = first.Imaginary - second.Imaginary;
    return math::Sqrt(real * real + imaginary * imaginary);
}
float64 MeasurePower(WaveField field)
{
    return field.Real * field.Real + field.Imaginary * field.Imaginary;
}
float64 GetWavenumber(const DetectorBench& bench)
{
    return 2 * math::kPi / static_cast<float64>(bench.Detector.WavelengthWorld);
}
/// Cylindrical coordinates about the edge of a half-plane, with the angle from its face through its front side.
struct EdgeCoordinates final
{
    float64 Radius = 0;
    float64 Angle = 0;
    float64 Along = 0;
};
EdgeCoordinates MeasureAboutEdge(const renderer::AnalyticSurface& halfPlane, math::Vector3d offsetWorld)
{
    const math::Vector3d axisX = Normalize(ToDouble(halfPlane.ShapeToWorld.Columns[0]));
    const math::Vector3d axisY = Normalize(ToDouble(halfPlane.ShapeToWorld.Columns[1]));
    const float64 x = math::Dot(offsetWorld, axisX);
    const float64 z = math::Dot(offsetWorld, math::Cross(axisX, axisY));
    const float64 angle = math::Atan2(z, x);
    return
    {
        .Radius = math::Sqrt(x * x + z * z),
        .Angle = angle < 0 ? angle + 2 * math::kPi : angle,
        .Along = math::Dot(offsetWorld, axisY),
    };
}
/// The exact field of the bench's light behind its first half-plane, whichever kind the light has.
WaveField EvaluateExactField(const DetectorBench& bench, math::Vector3d receiverWorld)
{
    const renderer::AnalyticSurface& halfPlane = bench.Surfaces[0];
    const math::Vector3d originWorld = ToDouble(halfPlane.ShapeToWorld.Translation);
    const EdgeCoordinates receiver = MeasureAboutEdge(halfPlane, receiverWorld - originWorld);
    if (bench.Light.Kind == renderer::LightKind::Point)
    {
        const EdgeCoordinates source = MeasureAboutEdge(halfPlane, ToDouble(bench.Light.Position) - originWorld);
        return wave_test::EvaluateHalfPlanePointField(
        {
            .SourceRadiusWorld = source.Radius,
            .ReceiverRadiusWorld = receiver.Radius,
            .AlongWorld = receiver.Along - source.Along,
            .AngleDifference = receiver.Angle - source.Angle,
            .Wavenumber = GetWavenumber(bench),
        });
    }
    const EdgeCoordinates source = MeasureAboutEdge(halfPlane, Normalize(ToDouble(bench.Light.Direction)) * -1.0);
    // The conductors' mean drops the image wave, which is the incident term of Sommerfeld's solution.
    return wave_test::EvaluateSommerfeldFunction(
        -math::Sqrt(2 * GetWavenumber(bench) * receiver.Radius * source.Radius) *
        math::Cos(0.5 * (receiver.Angle - source.Angle)));
}
/// A half-plane over x >= 0 at z = 0 and a detector row behind it that crosses the shadow boundary.
void MakeKnifeEdge(DetectorBench& outBench)
{
    constexpr uint32 COLUMNS = 33;
    outBench.AddSurface(AnalyticSurfaceKind::HalfPlane, {});
    outBench.Detector.Columns = COLUMNS;
    outBench.Detector.WidthWorld = 1.2F;
    outBench.Detector.HeightWorld = 0.1F;
}
/// The UTD edge of the bench's first screen that the detector evaluates.
renderer::internal::UtdEdge GetUtdEdge(const DetectorBench& bench, uint32 edgeIndex)
{
    renderer::AnalyticEdge edge;
    REQUIRE(renderer::TryGetAnalyticEdge({bench.Surfaces.GetData(), bench.SurfaceCount}, 0, edgeIndex, edge) == true);
    return renderer::internal::MakeScreenEdge(edge);
}
/// Require one status in every cell and zero values with it.
void CheckUnresolved(DetectorBench& inoutBench, VirtualDetectorStatus expected)
{
    for (const VirtualDetectorCell& cell : inoutBench.Measure())
    {
        CHECK(cell.Status == expected);
        CHECK(MeasurePower(cell.Field) == 0);
        CHECK(cell.RelativePower == 0);
    }
}
} // namespace

TEST_CASE("A virtual detector measures Sommerfeld's field behind a half-plane at every orientation",
          "[renderer][virtual-detector][wave-analytic]")
{
    struct Setup final
    {
        math::Vector3 PropagationBench;
        bool IsSkewed = false;
        bool HasUnevenScale = false;
    };
    constexpr usize SETUPS = 4;
    // Normal incidence, light tilted across the edge, light tilted along it (Keller's cone), and a half-plane whose
    // transform mirrors and stretches it without moving its edge or face.
    const StaticArray<Setup, SETUPS> setups{{
        { .PropagationBench = {0, 0, -1} },
        { .PropagationBench = {0.3F, 0, -0.95F}, .IsSkewed = true },
        { .PropagationBench = {0.1F, 0.5F, -0.85F}, .IsSkewed = true },
        { .PropagationBench = {0, 0, -1}, .IsSkewed = true, .HasUnevenScale = true },
    }};
    for (const Setup& setup : setups)
    {
        DetectorBench bench;
        MakeKnifeEdge(bench);
        bench.Light.Direction = setup.PropagationBench;
        if (setup.HasUnevenScale == true)
        {
            math::Affine3& shape = bench.Surfaces[0].ShapeToWorld;
            shape.Columns[0] = {3, 0, 0};
            shape.Columns[1] = {0, -0.5F, 0};
        }
        if (setup.IsSkewed == true)
        {
            testing::MoveBench(bench, testing::MakeSkewedBenchFrame());
        }
        usize visible = 0;
        const Array<VirtualDetectorCell> cells = bench.Measure();
        for (const VirtualDetectorCell& cell : cells)
        {
            const WaveField expected = EvaluateExactField(bench, cell.PositionWorld);
            CAPTURE(setup.IsSkewed, setup.HasUnevenScale, cell.PositionWorld.X, cell.Field.Real, cell.Field.Imaginary);
            CAPTURE(expected.Real, expected.Imaginary);
            CHECK(cell.Status == VirtualDetectorStatus::Measured);
            CHECK(MeasureDistance(cell.Field, expected) < EXACT_TOLERANCE);
            CHECK(math::Abs(cell.RelativePower - MeasurePower(expected)) < 4 * EXACT_TOLERANCE);
            const float64 direct = cell.IsDirectVisible == true ? 1 : 0;
            CHECK(cell.Field.Real == cell.DiffractedField.Real + direct);
            CHECK(cell.Field.Imaginary == cell.DiffractedField.Imaginary);
            visible += cell.IsDirectVisible == true ? 1 : 0;
        }
        // The row holds both sides of the shadow boundary.
        CHECK(visible > 0);
        CHECK(visible < cells.GetSize());
    }
}

TEST_CASE("Half the field, one quarter of the power, reaches a detector on the shadow boundary",
          "[renderer][virtual-detector]")
{
    constexpr float32 STEP_WORLD = 1e-5F;
    constexpr float64 STEP_TOLERANCE = 1e-3;
    DetectorBench bench;
    bench.AddSurface(AnalyticSurfaceKind::HalfPlane, {});
    const VirtualDetectorCell onBoundary = bench.Measure()[0];
    CHECK(math::Abs(onBoundary.RelativePower - QUARTER_POWER) < EXACT_TOLERANCE);
    CHECK(MeasureDistance(onBoundary.Field, {0.5, 0}) < EXACT_TOLERANCE);
    // The direct field switches between the two sides, and the total does not.
    bench.Detector.CenterWorld.X = -STEP_WORLD;
    const VirtualDetectorCell lit = bench.Measure()[0];
    bench.Detector.CenterWorld.X = STEP_WORLD;
    const VirtualDetectorCell shadowed = bench.Measure()[0];
    CHECK(lit.IsDirectVisible == true);
    CHECK(shadowed.IsDirectVisible == false);
    CHECK(MeasureDistance(lit.Field, shadowed.Field) < STEP_TOLERANCE);
}

TEST_CASE("A virtual detector measures a point source behind a half-plane within its stated bound",
          "[renderer][virtual-detector][wave-analytic]")
{
    struct Setup final
    {
        math::Vector3 SourceBench;
        float32 DetectorDepth = 0;
    };
    constexpr usize SETUPS = 3;
    const StaticArray<Setup, SETUPS> setups{{
        { .SourceBench = {-0.1F, 0, 0.5F}, .DetectorDepth = 1 },
        // Off the detector row along the edge, so the diffraction point is not the edge's origin.
        { .SourceBench = {0.05F, 0.8F, 0.6F}, .DetectorDepth = 0.4F },
        // Close to the smallest admitted kL.
        { .SourceBench = {-0.01F, 0, 0.02F}, .DetectorDepth = 0.03F },
    }};
    for (const Setup& setup : setups)
    {
        DetectorBench bench;
        MakeKnifeEdge(bench);
        bench.Light.Kind = renderer::LightKind::Point;
        bench.Light.Position = setup.SourceBench;
        bench.Detector.CenterWorld = {0, 0, -setup.DetectorDepth};
        bench.Detector.WidthWorld = setup.DetectorDepth;
        testing::MoveBench(bench, testing::MakeSkewedBenchFrame());
        const renderer::internal::UtdEdge edge = GetUtdEdge(bench, 0);
        for (const VirtualDetectorCell& cell : bench.Measure())
        {
            const renderer::internal::UtdEdgeField field =
                renderer::internal::EvaluateUtdEdgeField(edge,
                                                         ToDouble(bench.Light.Position),
                                                         cell.PositionWorld,
                                                         static_cast<float64>(bench.Detector.WavelengthWorld));
            const WaveField expected = EvaluateExactField(bench, cell.PositionWorld);
            CAPTURE(setup.DetectorDepth, cell.PositionWorld.X, field.DistanceWavenumber, cell.Status);
            CAPTURE(cell.Field.Real, cell.Field.Imaginary, expected.Real, expected.Imaginary);
            REQUIRE(cell.Status == VirtualDetectorStatus::Measured);
            CHECK(MeasureDistance(cell.Field, expected) <
                  POINT_ERROR_SCALE / field.DistanceWavenumber + EXACT_TOLERANCE);
        }
    }
}

TEST_CASE("An unbounded edge has no ends, and a finite edge keeps its endpoint test", "[renderer][virtual-detector]")
{
    constexpr float64 WAVELENGTH_WORLD = 0.005;
    const math::Vector3d sourceWorld{-0.1, 0, 0.5};
    renderer::internal::UtdEdge edge;
    edge.BeginWorld = {0, -1, 0};
    edge.EndWorld = {0, 1, 0};
    edge.FaceDirectionsWorld[0] = {1, 0, 0};
    edge.FaceCount = 1;
    renderer::internal::UtdEdge unbounded = edge;
    unbounded.IsUnbounded = true;
    const auto evaluate = [&](const renderer::internal::UtdEdge& source, float64 along) {
        return renderer::internal::EvaluateUtdEdgeField(source, sourceWorld, {0.1, along, -1}, WAVELENGTH_WORLD);
    };
    // The diffraction point lies inside the segment, then past its end.
    const renderer::internal::UtdEdgeField inside = evaluate(edge, 0.5);
    CHECK(inside.IsDiffracting == true);
    CHECK(MeasureDistance(inside.Field, evaluate(unbounded, 0.5).Field) == 0);
    CHECK(evaluate(edge, 8).IsDiffracting == false);
    const renderer::internal::UtdEdgeField outside = evaluate(unbounded, 8);
    CHECK(outside.IsDiffracting == true);
    CHECK(outside.PointWorld.Y > 1);
}

TEST_CASE("Finite screens converge to the half-plane that a virtual detector measures",
          "[renderer][virtual-detector][wave-analytic]")
{
    // A square screen over [0, size] by [-size / 2, size / 2] far from source and detector, where Fresnel-Kirchhoff's
    // paraxial integral holds: its field is one minus the product of the two axes' covered fractions.
    constexpr float32 DISTANCE_WORLD = 50;
    constexpr usize SIZES = 3;
    const StaticArray<float64, SIZES> sizesWorld{{1, 4, 16}};
    constexpr float64 PARAXIAL_TOLERANCE = 2e-3;
    DetectorBench bench;
    bench.AddSurface(AnalyticSurfaceKind::HalfPlane, {});
    bench.Light.Kind = renderer::LightKind::Point;
    bench.Light.Position = {0, 0, DISTANCE_WORLD};
    constexpr uint32 COLUMNS = 7;
    bench.Detector.Columns = COLUMNS;
    bench.Detector.WidthWorld = 1.4F;
    bench.Detector.CenterWorld = {0, 0, -DISTANCE_WORLD};
    const float64 distanceWorld = static_cast<float64>(DISTANCE_WORLD);
    // Fresnel numbers per metre on the screen, with the receiver's straight path at the origin.
    const float64 scale = math::Sqrt(4 / (static_cast<float64>(bench.Detector.WavelengthWorld) * distanceWorld));
    const Array<VirtualDetectorCell> cells = bench.Measure();
    float64 previousError = std::numeric_limits<float64>::max();
    for (const float64 sizeWorld : sizesWorld)
    {
        float64 largestError = 0;
        const WaveField aboveScreen = wave_test::EvaluateFresnelEdge(0.5 * sizeWorld * scale);
        const WaveField coveredAlong{1 - 2 * aboveScreen.Real, -2 * aboveScreen.Imaginary};
        for (const VirtualDetectorCell& cell : cells)
        {
            const float64 pierceWorld = 0.5 * cell.PositionWorld.X;
            const WaveField beyondEdge = wave_test::EvaluateFresnelEdge(-pierceWorld * scale);
            const WaveField beyondFarSide = wave_test::EvaluateFresnelEdge((sizeWorld - pierceWorld) * scale);
            const WaveField coveredAcross{beyondEdge.Real - beyondFarSide.Real,
                                          beyondEdge.Imaginary - beyondFarSide.Imaginary};
            const WaveField covered = wave_test::MultiplyReferenceFields(coveredAcross, coveredAlong);
            largestError = math::Max(largestError, MeasureDistance(cell.Field, {1 - covered.Real, -covered.Imaginary}));
        }
        CAPTURE(sizeWorld, largestError, previousError);
        // The omitted sides sit at Fresnel numbers of at least size * scale / 2 - 1.4; each leaks about 1 / (pi v).
        const float64 nearestSide = 0.5 * sizeWorld * scale;
        CHECK(largestError < previousError);
        CHECK(largestError < 4 / (math::kPi * nearestSide) + PARAXIAL_TOLERANCE);
        previousError = largestError;
    }
    CHECK(previousError < 0.05);
}

TEST_CASE("A virtual detector adds the fields of two edges coherently", "[renderer][virtual-detector][wave-analytic]")
{
    // A slit two metres wide between half-planes over x >= 1 and x <= -1.
    constexpr float32 DISTANCE_WORLD = 50;
    constexpr float64 PARAXIAL_TOLERANCE = 0.01;
    DetectorBench bench;
    bench.AddSurface(AnalyticSurfaceKind::HalfPlane, {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {1, 0, 0}});
    bench.AddSurface(AnalyticSurfaceKind::HalfPlane, {{{-1, 0, 0}, {0, -1, 0}, {0, 0, 1}}, {-1, 0, 0}});
    bench.Light.Kind = renderer::LightKind::Point;
    bench.Light.Position = {0, 0, DISTANCE_WORLD};
    constexpr uint32 COLUMNS = 41;
    bench.Detector.Columns = COLUMNS;
    bench.Detector.WidthWorld = 5;
    bench.Detector.CenterWorld = {0, 0, -DISTANCE_WORLD};
    const float64 scale = math::Sqrt(4 / (static_cast<float64>(bench.Detector.WavelengthWorld) * 50));
    float64 brightest = 0;
    for (const VirtualDetectorCell& cell : bench.Measure())
    {
        const float64 pierceWorld = 0.5 * cell.PositionWorld.X;
        const WaveField low = wave_test::EvaluateFresnelEdge((-1 - pierceWorld) * scale);
        const WaveField high = wave_test::EvaluateFresnelEdge((1 - pierceWorld) * scale);
        CAPTURE(cell.PositionWorld.X, cell.Status, cell.Field.Real, cell.Field.Imaginary);
        REQUIRE(cell.Status == VirtualDetectorStatus::Measured);
        CHECK(MeasureDistance(cell.Field, {low.Real - high.Real, low.Imaginary - high.Imaginary}) < PARAXIAL_TOLERANCE);
        brightest = math::Max(brightest, cell.RelativePower);
    }
    // Fringes, which an incoherent sum of the two edges would lack.
    CHECK(brightest > 1);
}

TEST_CASE("Selecting slit terms preserves both geometric shadows", "[renderer][virtual-detector][moving-knife]")
{
    DetectorBench bench;
    constexpr float32 HALF_WIDTH = 0.025F;
    constexpr uint32 COLUMNS = 65;
    constexpr uint32 CENTER = COLUMNS / 2;
    constexpr float64 SHADOW_LIMIT = 0.075;
    bench.AddSurface(AnalyticSurfaceKind::HalfPlane, {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {HALF_WIDTH, 0, 0}});
    bench.AddSurface(AnalyticSurfaceKind::HalfPlane, {{{-1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {-HALF_WIDTH, 0, 0}});
    bench.Light.Kind = renderer::LightKind::Point;
    bench.Light.Position = {0, 0, 0.5F};
    bench.Detector.WidthWorld = 0.8F;
    bench.Detector.Columns = COLUMNS;
    const Array<VirtualDetectorCell> complete = bench.Measure();
    using Row = StaticArray<VirtualDetectorCell, COLUMNS>;
    Row direct{};
    Row left{};
    Row right{};
    const renderer::RenderGraphSceneDescription scene = bench.Describe();
    REQUIRE(renderer::MeasureSelectedDetectorEdges(scene, testing::BENCH_SCENE_BYTES, 0, direct) ==
            rhi::RasterStatus::Ready);
    REQUIRE(renderer::MeasureSelectedDetectorEdges(scene, testing::BENCH_SCENE_BYTES, 1, right) ==
            rhi::RasterStatus::Ready);
    REQUIRE(renderer::MeasureSelectedDetectorEdges(scene, testing::BENCH_SCENE_BYTES, 2, left) ==
            rhi::RasterStatus::Ready);
    for (usize i = 0; i < COLUMNS; ++i)
    {
        const bool isOpen = math::Abs(complete[i].PositionWorld.X) < SHADOW_LIMIT;
        CHECK(direct[i].RelativePower == (isOpen == true ? 1 : 0));
        CHECK(direct[i].HasOmittedEdges == true);
        CHECK(left[i].HasOmittedEdges == true);
        CHECK(complete[i].HasOmittedEdges == false);
        CHECK(left[i].IsDirectVisible == isOpen);
        CHECK(right[i].IsDirectVisible == isOpen);
        const WaveField sum{left[i].Field.Real + right[i].Field.Real - direct[i].Field.Real,
                            left[i].Field.Imaginary + right[i].Field.Imaginary};
        CHECK(MeasureDistance(sum, complete[i].Field) < EXACT_TOLERANCE);
    }
    CHECK(MeasureDistance(left[CENTER].Field, right[CENTER].Field) < EXACT_TOLERANCE);
    CHECK(math::Abs(left[CENTER].RelativePower - complete[CENTER].RelativePower) > EXACT_TOLERANCE);
}

TEST_CASE("A cell's power is the mean over its footprint", "[renderer][virtual-detector]")
{
    constexpr uint32 SAMPLES = 3;
    constexpr uint32 COLUMNS = 8;
    constexpr uint32 ROWS = 2;
    DetectorBench coarse;
    MakeKnifeEdge(coarse);
    coarse.Detector.Columns = COLUMNS;
    coarse.Detector.Rows = ROWS;
    coarse.Detector.FootprintSamples = SAMPLES;
    DetectorBench fine;
    MakeKnifeEdge(fine);
    fine.Detector.Columns = COLUMNS * SAMPLES;
    fine.Detector.Rows = ROWS * SAMPLES;
    const Array<VirtualDetectorCell> cells = coarse.Measure();
    const Array<VirtualDetectorCell> points = fine.Measure();
    for (uint32 row = 0; row < ROWS; ++row)
    {
        for (uint32 column = 0; column < COLUMNS; ++column)
        {
            float64 power = 0;
            for (uint32 index = 0; index < SAMPLES * SAMPLES; ++index)
            {
                const uint32 fineRow = row * SAMPLES + index / SAMPLES;
                power += points[fineRow * COLUMNS * SAMPLES + column * SAMPLES + index % SAMPLES].RelativePower;
            }
            const VirtualDetectorCell& cell = cells[row * COLUMNS + column];
            CHECK(math::Abs(cell.RelativePower - power / (SAMPLES * SAMPLES)) < 1e-12);
            // The centre's field is the middle sample's.
            const VirtualDetectorCell& middle = points[(row * SAMPLES + 1) * COLUMNS * SAMPLES + column * SAMPLES + 1];
            CHECK(MeasureDistance(cell.Field, middle.Field) < 1e-9);
        }
    }
}

TEST_CASE("Calibrated detector integrates measured support and converges on a power gradient",
          "[renderer][virtual-detector]")
{
    constexpr float64 TOLERANCE = 1e-12;
    DetectorBench bench;
    renderer::VirtualDetector& detector = bench.Detector;
    detector.WidthWorld = 2;
    detector.HeightWorld = 1;
    detector.Response = renderer::VirtualDetectorResponse::LinearXV1;
    detector.FootprintSamples = renderer::MAX_VIRTUAL_DETECTOR_FOOTPRINT_SAMPLES;
    detector.Columns = 4;
    Array<VirtualDetectorCell> cells = bench.Measure();
    const auto integrate = [&]() {
        return renderer::IntegrateVirtualDetectorPower(detector, {cells.GetData(), cells.GetSize()});
    };
    const renderer::VirtualDetectorPower flat = integrate();
    CHECK(flat.MeasuredCells == detector.Columns);
    CHECK(flat.EffectiveArea == 2);
    CHECK(flat.IntegratedRelativePower == 2);
    CHECK(flat.MeanRelativePower == 1);
    constexpr usize MASK_SIZE = 4;
    StaticArray<uint8, MASK_SIZE> mask{{1, 0, 0, 0}};
    cells[1].Status = VirtualDetectorStatus::NearEdge;
    cells[2].RelativePower = 2;
    const auto integrateMask = [&]() {
        return renderer::IntegrateVirtualDetectorPower(detector,
                                                       {cells.GetData(), cells.GetSize()},
                                                       {mask.GetData(), mask.GetSize()});
    };
    const renderer::VirtualDetectorPower partial = integrateMask();
    CHECK(partial.MeasuredCells == 2);
    CHECK(partial.EffectiveArea == 1.5);
    CHECK(partial.IntegratedRelativePower == 2.125);
    CHECK(math::Abs(partial.MeanRelativePower - 2.125 / 1.5) < TOLERANCE);
    mask[2] = 1;
    mask[3] = 1;
    CHECK(integrateMask().MeasuredCells == 0);
    CHECK(integrateMask().EffectiveArea == 0);

    // P(u) = u on [0,1]. Its uniform mean is 1/2, its calibrated mean is the integral of 2u², or 2/3.
    detector.FootprintSamples = 1;
    float64 previousError = 1;
    for (const uint32 columns : {1U, 2U, 4U, 8U, 16U})
    {
        detector.Columns = columns;
        cells = bench.Measure();
        for (VirtualDetectorCell& cell : cells)
        {
            cell.RelativePower = (cell.PositionWorld.X + 1) / 2;
        }
        detector.Response = renderer::VirtualDetectorResponse::UniformV1;
        CHECK(integrate().MeanRelativePower == 0.5);
        detector.Response = renderer::VirtualDetectorResponse::LinearXV1;
        const float64 error = 2.0 / 3.0 - integrate().MeanRelativePower;
        CHECK(error < previousError);
        CHECK(math::Abs(error - 1.0 / (6 * columns * columns)) < TOLERANCE);
        previousError = error;
    }
}

TEST_CASE("Calibrated footprints weight power after field evaluation and never fill a missing sample",
          "[renderer][virtual-detector]")
{
    DetectorBench bench;
    bench.Detector.FootprintSamples = 2;
    bench.Detector.Response = renderer::VirtualDetectorResponse::LinearXV1;
    // Only the left pair of midpoints meet the quad. The centre and right pair are clear.
    bench.AddQuad({-0.25F, 0, 0}, {0.1F, 0, 0}, {0, 1, 0});
    const VirtualDetectorCell rejected = bench.Measure()[0];
    CHECK(rejected.Status == VirtualDetectorStatus::UnmodelledGeometry);
    CHECK(rejected.RelativePower == 0);
    bench.Detector.Geometry = renderer::VirtualDetectorGeometry::BlockOnly;
    const VirtualDetectorCell weighted = bench.Measure()[0];
    REQUIRE(weighted.Status == VirtualDetectorStatus::Measured);
    CHECK(weighted.HasBlockedPath == true);
    CHECK(weighted.Field.Real == 1);
    CHECK(weighted.RelativePower == 0.75);
    bench.Detector.Response = renderer::VirtualDetectorResponse::UniformV1;
    CHECK(bench.Measure()[0].RelativePower == 0.5);
}

TEST_CASE("Geometry without a diffraction model never changes a field silently", "[renderer][virtual-detector]")
{
    // The lit cell at x = -0.6 sees the light directly. The edge's path runs from the light over the origin.
    const auto makeBench = [](DetectorBench& outBench) {
        outBench.AddSurface(AnalyticSurfaceKind::HalfPlane, {});
        outBench.Light.Kind = renderer::LightKind::Point;
        outBench.Light.Position = {-0.2F, 0, 1};
        outBench.Detector.CenterWorld = {-0.6F, 0, -1};
    };
    DetectorBench clear;
    makeBench(clear);
    const VirtualDetectorCell reference = clear.Measure()[0];
    REQUIRE(reference.Status == VirtualDetectorStatus::Measured);
    CHECK(MeasurePower(reference.DiffractedField) > 0);
    CHECK(reference.HasBlockedPath == false);
    // A mesh and a sphere that no straight or edge path meets leave the field unchanged, bit for bit.
    DetectorBench aside;
    makeBench(aside);
    aside.AddQuad({3, 0, 0.5F}, {0.05F, 0, 0}, {0, 0.05F, 0});
    aside.AddSurface(AnalyticSurfaceKind::Sphere, {{{0.1F, 0, 0}, {0, 0.1F, 0}, {0, 0, 0.1F}}, {-3, 0, 0.5F}});
    CHECK(MeasureDistance(aside.Measure()[0].Field, reference.Field) == 0);

    struct Blocker final
    {
        math::Vector3 CenterWorld;
        bool IsOnDirectPath = false;
    };
    constexpr usize BLOCKERS = 3;
    // On the edge path's source leg, on its receiver leg, and on the straight path.
    const StaticArray<Blocker, BLOCKERS> blockers{{
        { .CenterWorld = {-0.1F, 0, 0.5F} },
        { .CenterWorld = {-0.3F, 0, -0.5F} },
        { .CenterWorld = {-0.4F, 0, 0}, .IsOnDirectPath = true },
    }};
    for (const Blocker& blocker : blockers)
    {
        for (const bool isMesh : {true, false})
        {
            CAPTURE(blocker.CenterWorld.X, isMesh);
            DetectorBench bench;
            makeBench(bench);
            if (isMesh == true)
            {
                bench.AddQuad(blocker.CenterWorld, {0.03F, 0, 0}, {0, 0.03F, 0});
            }
            else
            {
                bench.AddSurface(AnalyticSurfaceKind::Sphere,
                                 {{{0.03F, 0, 0}, {0, 0.03F, 0}, {0, 0, 0.03F}}, blocker.CenterWorld});
            }
            CheckUnresolved(bench, VirtualDetectorStatus::UnmodelledGeometry);
            bench.Detector.Geometry = renderer::VirtualDetectorGeometry::BlockOnly;
            const VirtualDetectorCell cell = bench.Measure()[0];
            CHECK(cell.Status == VirtualDetectorStatus::Measured);
            CHECK(cell.HasBlockedPath == true);
            CHECK(cell.IsDirectVisible == (blocker.IsOnDirectPath == false));
            const WaveField expected = blocker.IsOnDirectPath == true ? reference.DiffractedField : WaveField{1, 0};
            CHECK(MeasureDistance(cell.Field, expected) == 0);
        }
    }
}

TEST_CASE("A scene outside the detector's model reports why and holds no field", "[renderer][virtual-detector]")
{
    DetectorBench bench;
    MakeKnifeEdge(bench);
    SECTION("No lit light")
    {
        bench.Light.Intensity = 0;
        CheckUnresolved(bench, VirtualDetectorStatus::SourceCount);
    }
    SECTION("A spot light")
    {
        bench.Light.Kind = renderer::LightKind::Spot;
        CheckUnresolved(bench, VirtualDetectorStatus::SourceKind);
    }
    SECTION("A partially coherent light")
    {
        bench.Light.AngularRadiusRadians = 0.005F;
        CheckUnresolved(bench, VirtualDetectorStatus::SourceExtent);
        bench.Light.AngularRadiusRadians = 0;
        bench.Light.CoherenceWidthMeters = 1;
        CheckUnresolved(bench, VirtualDetectorStatus::SourceExtent);
    }
    SECTION("Too many half-planes")
    {
        for (uint32 index = 0; index < renderer::MAX_VIRTUAL_DETECTOR_EDGES; ++index)
        {
            bench.AddSurface(AnalyticSurfaceKind::HalfPlane, {});
        }
        CheckUnresolved(bench, VirtualDetectorStatus::EdgeCapacity);
    }
    SECTION("Too many edges of a mask and a half-plane")
    {
        bench.AddMask(testing::BENCH_DOUBLE_SLIT, {});
        CheckUnresolved(bench, VirtualDetectorStatus::EdgeCapacity);
    }
    SECTION("A half-plane in another's edge path")
    {
        // The second screen, half a metre behind the first, also covers the first edge's path to every cell.
        bench.AddSurface(AnalyticSurfaceKind::HalfPlane, {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {-2, 0, -0.5F}});
        CheckUnresolved(bench, VirtualDetectorStatus::MultipleDiffraction);
    }
    SECTION("A detector on the half-plane")
    {
        bench.Detector.CenterWorld = {1, 0, 0};
        CheckUnresolved(bench, VirtualDetectorStatus::EdgePlane);
    }
    SECTION("A point light within a few wavelengths of the edge")
    {
        bench.Light.Kind = renderer::LightKind::Point;
        bench.Light.Position = {0, 0, 0.005F};
        CheckUnresolved(bench, VirtualDetectorStatus::NearEdge);
    }
}

TEST_CASE("A distance field leaves a detector unmeasured instead of being ignored",
          "[renderer][virtual-detector][bounded-field]")
{
    DetectorBench bench;
    MakeKnifeEdge(bench);
    REQUIRE(renderer::ResolveVirtualDetectorSource(bench.MakeInputs()).Status == VirtualDetectorStatus::Measured);
    renderer::BoundedField field;
    renderer::SceneShaderInputs inputs = bench.MakeInputs();
    inputs.Fields = {&field, 1};
    const renderer::VirtualDetectorSource source = renderer::ResolveVirtualDetectorSource(inputs);
    CHECK(source.Status == VirtualDetectorStatus::FieldGeometry);
    CHECK(source.LightId == testing::BENCH_LIGHT_ID);
}

TEST_CASE("A scene with too many edges for the detector keeps its light for other estimators",
          "[renderer][virtual-detector][planar-mask]")
{
    DetectorBench bench;
    bench.Light.Kind = renderer::LightKind::Point;
    bench.Light.Position = {0, 0, 2};
    bench.AddMask(testing::BENCH_DOUBLE_SLIT, {});
    CHECK(renderer::ResolveVirtualDetectorSource(bench.MakeInputs()).Status == VirtualDetectorStatus::Measured);
    bench.AddSurface(AnalyticSurfaceKind::HalfPlane, {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {0, 0, -0.5F}});
    const renderer::VirtualDetectorSource source = renderer::ResolveVirtualDetectorSource(bench.MakeInputs());
    CHECK(source.Status == VirtualDetectorStatus::EdgeCapacity);
    CHECK(source.LightId == testing::BENCH_LIGHT_ID);
    CHECK(source.IsPlaneWave == false);
    CHECK(source.PositionOrDirectionWorld == bench.Light.Position);
}

TEST_CASE("Two lit lights leave a detector without a coherence group", "[renderer][virtual-detector]")
{
    DetectorBench bench;
    MakeKnifeEdge(bench);
    StaticArray<renderer::DirectLight, 2> lights{{bench.Light, bench.Light}};
    lights[1].SourceId = testing::BENCH_LIGHT_ID + 1;
    renderer::SceneShaderInputs inputs = bench.MakeInputs();
    inputs.Lights = {lights.GetData(), lights.GetSize()};
    CHECK(renderer::ResolveVirtualDetectorSource(inputs).Status == VirtualDetectorStatus::SourceCount);
    lights[1].Intensity = 0;
    const renderer::VirtualDetectorSource source = renderer::ResolveVirtualDetectorSource(inputs);
    CHECK(source.Status == VirtualDetectorStatus::Measured);
    CHECK(source.LightId == testing::BENCH_LIGHT_ID);
    CHECK(source.IsPlaneWave == true);
}

TEST_CASE("An invalid virtual detector is refused with its reason", "[renderer][virtual-detector]")
{
    using Error = renderer::VirtualDetectorError;
    DetectorBench bench;
    MakeKnifeEdge(bench);
    renderer::VirtualDetector& detector = bench.Detector;
    Error expected = Error::None;
    CHECK(renderer::ValidateVirtualDetector(detector) == Error::None);
    SECTION("Identity")
    {
        detector.SourceId = 0;
        expected = Error::Identity;
    }
    SECTION("Axes that are not perpendicular")
    {
        detector.AxisYWorld = {0.6F, 0.8F, 0};
        expected = Error::Frame;
    }
    SECTION("A centre that is not finite")
    {
        detector.CenterWorld.X = std::numeric_limits<float32>::quiet_NaN();
        expected = Error::Frame;
    }
    SECTION("An empty window")
    {
        detector.HeightWorld = 0;
        expected = Error::Window;
    }
    SECTION("Too many cells")
    {
        detector.Columns = renderer::MAX_VIRTUAL_DETECTOR_CELLS;
        detector.Rows = 2;
        expected = Error::Cells;
    }
    SECTION("A footprint without samples")
    {
        detector.FootprintSamples = 0;
        expected = Error::Footprint;
    }
    SECTION("Too many samples")
    {
        detector.Columns = renderer::MAX_VIRTUAL_DETECTOR_CELLS;
        detector.FootprintSamples = renderer::MAX_VIRTUAL_DETECTOR_FOOTPRINT_SAMPLES;
        expected = Error::Samples;
    }
    SECTION("Unknown response")
    {
        detector.Response = static_cast<renderer::VirtualDetectorResponse>(2);
        expected = Error::Response;
    }
    SECTION("No wavelength")
    {
        detector.WavelengthWorld = 0;
        expected = Error::Wavelength;
    }
    CHECK(renderer::ValidateVirtualDetector(detector) == expected);
    // Scene preparation refuses it too, and names it.
    renderer::SceneShaderDiagnostics diagnostics;
    renderer::RenderGraphSceneDescription scene = bench.Describe();
    scene.DiagnosticsOrNull = &diagnostics;
    renderer::ReferenceCaptureDescription camera;
    camera.OrthographicCamera = true;
    core::UniquePtr<renderer::internal::ReferenceJob> job;
    CHECK(renderer::internal::BuildMaterialGraphRayScene(scene, camera, testing::BENCH_SCENE_BYTES, job) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(diagnostics.DetectorError == expected);
    CHECK(diagnostics.ErrorSourceId == detector.SourceId);
}

TEST_CASE("A detector record keeps its values, metadata and status", "[renderer][virtual-detector]")
{
    constexpr usize WORDS = LUDUS_DETECTOR_CELL_BYTES / sizeof(uint32);
    constexpr uint32 HEADER = LUDUS_DETECTOR_RECORD_REVISION |
                              (LUDUS_DETECTOR_STATUS_MEASURED << LUDUS_DETECTOR_HEADER_STATUS_SHIFT) |
                              LUDUS_DETECTOR_HEADER_DIRECT;
    constexpr usize HEADER_WORD = 3;
    StaticArray<uint32, WORDS> words{{std::bit_cast<uint32>(0.5F),
                                      std::bit_cast<uint32>(-0.25F),
                                      std::bit_cast<uint32>(0.3125F),
                                      HEADER,
                                      std::bit_cast<uint32>(1.0F),
                                      std::bit_cast<uint32>(2.0F),
                                      std::bit_cast<uint32>(3.0F),
                                      64U | (32U << LUDUS_DETECTOR_EXTENT_ROWS_SHIFT),
                                      std::bit_cast<uint32>(-0.5F),
                                      std::bit_cast<uint32>(-0.25F),
                                      5,
                                      1}};
    const auto decode = [&words](renderer::VirtualDetectorRecord& outRecord) {
        return renderer::TryDecodeVirtualDetectorRecord(
            {reinterpret_cast<const uint8*>(words.GetData()), sizeof(words)},
            outRecord);
    };
    renderer::VirtualDetectorRecord record;
    REQUIRE(decode(record) == true);
    CHECK(record.Cell.Status == VirtualDetectorStatus::Measured);
    CHECK(record.Cell.IsDirectVisible == true);
    CHECK(record.Cell.HasBlockedPath == false);
    CHECK(record.Cell.Field.Imaginary == -0.25);
    CHECK(record.Cell.DiffractedField.Real == -0.5);
    CHECK(record.Cell.RelativePower == 0.3125);
    CHECK(record.Cell.PositionWorld.Z == 3);
    CHECK(record.Columns == 64);
    CHECK(record.Rows == 32);
    CHECK(record.SourceGeneration == (uint64{1} << 32 | 5));
    // Another revision or an unknown status is not a record; zeroed memory is a cell that no pass wrote.
    words[HEADER_WORD] = HEADER + 1;
    CHECK(decode(record) == false);
    words[HEADER_WORD] =
        LUDUS_DETECTOR_RECORD_REVISION | (LUDUS_DETECTOR_STATUS_COUNT << LUDUS_DETECTOR_HEADER_STATUS_SHIFT);
    CHECK(decode(record) == false);
    CHECK(record.Columns == 64);
    words = {};
    REQUIRE(decode(record) == true);
    CHECK(record.Cell.Status == VirtualDetectorStatus::Unwritten);
    CHECK(renderer::TryDecodeVirtualDetectorRecord({}, record) == false);
}

TEST_CASE("Every detector status and error explains itself", "[renderer][virtual-detector]")
{
    for (uint32 status = 0; status < LUDUS_DETECTOR_STATUS_COUNT; ++status)
    {
        CHECK(renderer::DescribeVirtualDetectorStatus(static_cast<VirtualDetectorStatus>(status))[0] != '\0');
    }
    CHECK(renderer::DescribeVirtualDetectorError(renderer::VirtualDetectorError::Wavelength)[0] != '\0');
}

TEST_CASE("A World knife uses the visibility transform and owns only its endpoint",
          "[renderer][virtual-detector][world]")
{
    DetectorBench bench;
    MakeKnifeEdge(bench);
    math::Affine3& frame = bench.Surfaces[0].ShapeToWorld;
    frame = {{{0, -1, 0}, {-1, 0, 0}, {0, 0, 1}}, {2, 1, 0}};
    renderer::RenderGraphSceneDescription scene = bench.Describe();
    scene.SourceGeneration = 7;
    const renderer::OpticalIdentity owner{testing::BENCH_FIRST_SURFACE_ID, scene.SourceGeneration};
    renderer::WorldKnifeEdge edge;
    REQUIRE(renderer::TryGetWorldKnifeEdge(scene, owner, edge) == true);
    CHECK(edge.OriginWorld == frame.Translation);
    CHECK(edge.DirectionWorld == frame.Columns[1]);
    CHECK(edge.CoveredDirectionWorld == frame.Columns[0]);
    CHECK(edge.NormalWorld == frame.Columns[2]);
    renderer::AnalyticSurfaceHit hit;
    CHECK(renderer::TryTraceAnalyticSurfaces(scene.Inputs.AnalyticSurfaces, {2, 0, 1}, {0, 0, -1}, 0, 2, hit) == true);
    CHECK(hit.SourceId == edge.Owner.SourceId);
    CHECK(renderer::TryTraceAnalyticSurfaces(scene.Inputs.AnalyticSurfaces, {2, 2, 1}, {0, 0, -1}, 0, 2, hit) == false);
    bool isBlocked = true;
    REQUIRE(renderer::TryTestWorldEdgeLeg(scene, edge, 10, {-8, 1, 1}, isBlocked) == true);
    CHECK(isBlocked == false);
    CHECK(renderer::TryTestWorldEdgeLeg(scene, edge, 10, {-8, 0, 0}, isBlocked) == false);
    bench.AddSurface(AnalyticSurfaceKind::Plane, {});
    scene.Inputs = bench.MakeInputs();
    REQUIRE(renderer::TryTestWorldEdgeLeg(scene, edge, 10, {-8, 1, 1}, isBlocked) == true);
    CHECK(isBlocked == true);
    ++scene.SourceGeneration;
    CHECK(renderer::TryTestWorldEdgeLeg(scene, edge, 10, {-8, 1, 1}, isBlocked) == false);
    CHECK(renderer::TryGetWorldKnifeEdge(scene, owner, edge) == false);
    --scene.SourceGeneration;
    frame.Columns[0] = {0, 2, 0};
    CHECK(renderer::TryGetWorldKnifeEdge(scene, owner, edge) == false);
    frame.Columns[0] = {0.2F, 1, 0};
    CHECK(renderer::TryGetWorldKnifeEdge(scene, owner, edge) == false);
    frame.Columns[0] = {};
    CHECK(renderer::TryGetWorldKnifeEdge(scene, owner, edge) == false);
    frame.Columns[0] = {0, 1, 0};
    CHECK(renderer::TryTestWorldEdgeLeg(scene, edge, 10, {-8, 1, 1}, isBlocked) == false);
    bench.Surfaces[1].SourceId = owner.SourceId;
    CHECK(renderer::TryGetWorldKnifeEdge(scene, owner, edge) == false);
    CHECK(edge.CoveredDirectionWorld.Y == -1);
}

TEST_CASE("A World source and passive plane resolve separately and agree before measuring",
          "[renderer][virtual-detector][world]")
{
    using renderer::VirtualDetectorError;
    DetectorBench bench;
    bench.Light.Kind = renderer::LightKind::Point;
    bench.Light.Position = {0, 0, 1};
    renderer::RenderGraphSceneDescription scene = bench.Describe();
    scene.SourceGeneration = 1;
    renderer::DirectLight source;
    renderer::VirtualDetector plane;
    scene.Inputs.DetectorOrNull = nullptr;
    REQUIRE(renderer::TryGetWorldPointSource(scene, {bench.Light.SourceId, 1}, source) == true);
    CHECK(source.Position == bench.Light.Position);
    scene.Inputs = bench.MakeInputs();
    scene.Inputs.Lights = {};
    REQUIRE(renderer::TryGetWorldSensorPlane(scene, {bench.Detector.SourceId, 1}, plane) == true);
    CHECK(plane.CenterWorld == bench.Detector.CenterWorld);
    CHECK(scene.Inputs.AnalyticSurfaces.IsEmpty() == true);
    scene.Inputs = bench.MakeInputs();
    CHECK(renderer::ValidateDetectorMeasurement(scene.Inputs) == VirtualDetectorError::None);
    const float32 other = plane.WavelengthWorld * 2;
    CHECK(renderer::ValidateDetectorMeasurement(scene.Inputs, other) == VirtualDetectorError::WavelengthConflict);
    bench.Light.WavelengthWorld = other;
    CHECK(renderer::ValidateDetectorMeasurement(scene.Inputs) == VirtualDetectorError::WavelengthConflict);
    renderer::SceneShaderDiagnostics diagnostics;
    scene.DiagnosticsOrNull = &diagnostics;
    renderer::ReferenceCaptureDescription camera;
    camera.OrthographicCamera = true;
    core::UniquePtr<renderer::internal::ReferenceJob> job;
    CHECK(renderer::internal::BuildMaterialGraphRayScene(scene, camera, testing::BENCH_SCENE_BYTES, job) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(diagnostics.DetectorError == VirtualDetectorError::WavelengthConflict);
    VirtualDetectorCell cell;
    cell.RelativePower = 2;
    CHECK(renderer::MeasureVirtualDetector(scene, testing::BENCH_SCENE_BYTES, {&cell, 1}) != rhi::RasterStatus::Ready);
    CHECK(cell.RelativePower == 2);
    bench.Light.WavelengthWorld = plane.WavelengthWorld;
    CHECK(renderer::ValidateDetectorMeasurement(scene.Inputs, plane.WavelengthWorld) == VirtualDetectorError::None);
}
