// CPU checks of planar masks (issue 4166): membership, intersection, edges and segment tests against the engine's
// independent planar constructive geometry and against half-planes, the detector's field behind them against
// Fresnel-Kirchhoff openings, the detector's cell frame, and admission. No GPU is used.

#include "../../../../tests/sdk_consumer/planar_screen_fixture.h"
#include "../src/internal/reference_data.h"
#include "../src/internal/render_graph_ray_scene.h"
#include "virtual_detector_bench.h"
#include "wave_diffraction_reference.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/geometry/planar_csg.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/planar_screen.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

#include <catch2/catch_test_macros.hpp>

#include <limits>

using namespace ludus::foundation;
namespace format = ludus::content::scene_format;
namespace geometry = ludus::foundation::geometry;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace testing = ludus::graphics::renderer::testing;
using renderer::AnalyticSurfaceKind;
using renderer::PlanarMask;
using renderer::VirtualDetectorCell;
using renderer::VirtualDetectorStatus;
using renderer::WaveField;
using testing::DetectorBench;

namespace
{
constexpr float64 TOLERANCE_WORLD = 1e-6;
constexpr usize REGION_BYTES = usize{64} * 1024;

math::Vector3d ToDouble(math::Vector3 value)
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}
float64 MeasureLength(math::Vector3d value)
{
    return math::Sqrt(math::Dot(value, value));
}
float64 MeasureDistance(WaveField first, WaveField second)
{
    const float64 real = first.Real - second.Real;
    const float64 imaginary = first.Imaginary - second.Imaginary;
    return math::Sqrt(real * real + imaginary * imaginary);
}
/// The plane minus one strip per opening, evaluated by code that shares nothing with the mask.
void BuildStripScreen(const PlanarMask& mask, geometry::PlanarRegion& outRegion)
{
    constexpr usize SINGLE_NODES = 3;
    constexpr usize DOUBLE_NODES = 5;
    StaticArray<geometry::PlanarNode, DOUBLE_NODES> nodes{};
    for (usize index = 0; index < nodes.GetSize(); ++index)
    {
        nodes[index].Id = index + 1;
    }
    nodes[0].Operation = geometry::PlanarOperation::Plane;
    for (usize opening = 0; opening < mask.OpeningCount; ++opening)
    {
        const float64 begin = static_cast<float64>(mask.Openings[opening].BeginLocal);
        const float64 end = static_cast<float64>(mask.Openings[opening].EndLocal);
        nodes[1 + opening].Operation = geometry::PlanarOperation::Strip;
        nodes[1 + opening].CentreU = 0.5 * (begin + end);
        nodes[1 + opening].Width = end - begin;
    }
    const usize count = mask.OpeningCount == 1 ? SINGLE_NODES : DOUBLE_NODES;
    if (mask.OpeningCount == 2)
    {
        nodes[count - 2].Operation = geometry::PlanarOperation::Union;
        nodes[count - 2].First = 1;
        nodes[count - 2].Second = 2;
    }
    nodes[count - 1].Operation = geometry::PlanarOperation::Difference;
    nodes[count - 1].First = 0;
    nodes[count - 1].Second = count - 2;
    geometry::PlanarConstruction construction;
    construction.Nodes = {nodes.GetData(), count};
    construction.Root = count - 1;
    construction.MaxBytes = REGION_BYTES;
    construction.IsStrictSlitScreen = true;
    REQUIRE(geometry::TryEvaluatePlanarRegion(construction, outRegion) == geometry::GeometryStatus::Success);
}
/// A mask surface with uneven scales, mirrored when isMirrored is set.
renderer::AnalyticSurface MakeSkewedMask(const PlanarMask& mask, bool isMirrored)
{
    DetectorBench bench;
    bench.AddMask(mask, {{{isMirrored == true ? -2.0F : 2.0F, 0, 0}, {0, 0.5F, 0}, {0, 0, 3}}, {0.1F, 0.2F, 0.3F}});
    testing::MoveBench(bench, testing::MakeSkewedBenchFrame());
    return bench.Surfaces[0];
}
math::Vector3d MapPoint(const math::Affine3& map, math::Vector3d point)
{
    return ToDouble(map.Translation) + ToDouble(map.Columns[0]) * point.X + ToDouble(map.Columns[1]) * point.Y +
           ToDouble(map.Columns[2]) * point.Z;
}
/// The segment between two points without margins.
renderer::AnalyticScreenSegment MakeSegment(math::Vector3d beginWorld, math::Vector3d endWorld, float64 marginWorld)
{
    const float64 lengthWorld = MeasureLength(endWorld - beginWorld);
    return
    {
        .OriginWorld = beginWorld,
        .DirectionWorld = (endWorld - beginWorld) * (1 / lengthWorld),
        .MinDistanceWorld = marginWorld,
        .MaxDistanceWorld = lengthWorld - marginWorld,
    };
}
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a cell count, then a width in world units
void MakeRow(DetectorBench& outBench, uint32 columns, float32 widthWorld)
{
    outBench.Light.Kind = renderer::LightKind::Point;
    outBench.Light.Position = {0, 0, 0.5F};
    outBench.Detector.Columns = columns;
    outBench.Detector.WidthWorld = widthWorld;
    outBench.Detector.HeightWorld = 0.1F;
}
} // namespace

TEST_CASE("Planar mask membership and edges agree with independent strip geometry", "[renderer][planar-mask]")
{
    constexpr uint32 SWEEP = 401;
    constexpr float64 SWEEP_EXTENT = 0.2;
    for (const PlanarMask& mask : {testing::BENCH_SINGLE_SLIT, testing::BENCH_DOUBLE_SLIT})
    {
        geometry::PlanarRegion region;
        BuildStripScreen(mask, region);
        const format::PlanarMaskBoundaries boundaries = format::GetPlanarMaskBoundaries(mask);
        for (uint32 index = 0; index < SWEEP; ++index)
        {
            // Off the round values that the boundaries take.
            const float64 x = SWEEP_EXTENT * (2.0 * index / (SWEEP - 1) - 1) + 1e-4;
            CAPTURE(mask.OpeningCount, x);
            CHECK(format::IsPlanarMaskOpen(boundaries, x) == (geometry::IsPlanarOccupied(region, x) == false));
        }
        const renderer::AnalyticSurface surface{testing::BENCH_FIRST_SURFACE_ID,
                                                AnalyticSurfaceKind::PlanarMask,
                                                {},
                                                0,
                                                mask};
        REQUIRE(renderer::GetAnalyticEdgeCount(surface) == region.Boundaries.GetSize());
        CHECK(region.Boundaries.GetSize() == static_cast<usize>(mask.OpeningCount) * 2);
        for (uint32 index = 0; index < region.Boundaries.GetSize(); ++index)
        {
            renderer::AnalyticEdge edge;
            REQUIRE(renderer::TryGetAnalyticEdge({&surface, 1}, 0, index, edge) == true);
            CHECK(edge.BoundaryId == index);
            CHECK(edge.SourceId == testing::BENCH_FIRST_SURFACE_ID);
            CHECK(math::Abs(static_cast<float64>(edge.BoundaryLocal) - region.Boundaries[index].U) < TOLERANCE_WORLD);
            const float64 side = region.Boundaries[index].OccupiedSide == geometry::PlanarSide::Positive ? 1 : -1;
            CHECK(MeasureLength(edge.OpaqueSideWorld - math::Vector3d{side, 0, 0}) < TOLERANCE_WORLD);
        }
    }
    // The blocked centre of a double slit.
    CHECK(format::IsPlanarMaskOpen(format::GetPlanarMaskBoundaries(testing::BENCH_DOUBLE_SLIT), 0) == false);
}

TEST_CASE("Rays meet a planar mask exactly where it is opaque in every frame", "[renderer][planar-mask]")
{
    constexpr uint32 COLUMNS = 97;
    constexpr float64 EXTENT_LOCAL = 0.2;
    for (const PlanarMask& mask : {testing::BENCH_KNIFE_EDGE, testing::BENCH_SINGLE_SLIT, testing::BENCH_DOUBLE_SLIT})
    {
        for (const bool isMirrored : {false, true})
        {
            const renderer::AnalyticSurface surface = MakeSkewedMask(mask, isMirrored);
            uint32 hits = 0;
            for (uint32 index = 0; index < COLUMNS; ++index)
            {
                const float64 x = EXTENT_LOCAL * (2.0 * index / (COLUMNS - 1) - 1) + 1e-4;
                const math::Vector3d targetWorld = MapPoint(surface.ShapeToWorld, {x, 0.4, 0});
                const math::Vector3d originWorld = MapPoint(surface.ShapeToWorld, {0.05, -0.3, 0.7});
                const float64 lengthWorld = MeasureLength(targetWorld - originWorld);
                renderer::AnalyticSurfaceHit hit;
                const bool isHit = renderer::TryTraceAnalyticSurfaces({&surface, 1},
                                                                      originWorld,
                                                                      (targetWorld - originWorld) * (1 / lengthWorld),
                                                                      0,
                                                                      std::numeric_limits<float64>::infinity(),
                                                                      hit);
                // Written out instead of asking the mask: the half-line, the slit, or the two slits.
                const float64 distance = math::Abs(x);
                const bool isOpen = mask.Flags != 0          ? x < 0
                                    : mask.OpeningCount == 1 ? distance < 0.025
                                                             : distance > 0.08 && distance < 0.12;
                CAPTURE(mask.OpeningCount, mask.Flags, isMirrored, x);
                REQUIRE(isHit == (isOpen == false));
                if (isHit == true)
                {
                    ++hits;
                    CHECK(hit.IsFrontFace == true);
                    CHECK(math::Abs(hit.DistanceWorld - lengthWorld) < TOLERANCE_WORLD);
                }
            }
            CHECK(hits > 0);
            CHECK(hits < COLUMNS);
        }
    }
}

TEST_CASE("A mask's boundary is opaque, and rays in its plane miss it", "[renderer][planar-mask]")
{
    const renderer::AnalyticSurface surface{1, AnalyticSurfaceKind::PlanarMask, {}, 0, testing::BENCH_DOUBLE_SLIT};
    renderer::AnalyticSurfaceHit hit;
    const auto trace = [&surface, &hit](math::Vector3d origin, math::Vector3d direction) {
        return renderer::TryTraceAnalyticSurfaces({&surface, 1}, origin, direction, 0, 10, hit);
    };
    for (uint32 index = 0; index < renderer::GetAnalyticEdgeCount(surface); ++index)
    {
        renderer::AnalyticEdge edge;
        REQUIRE(renderer::TryGetAnalyticEdge({&surface, 1}, 0, index, edge) == true);
        CHECK(trace({edge.PointWorld.X, 5000, 1}, {0, 0, -1}) == true);
    }
    CHECK(trace({0, 0, 0}, {1, 0, 0}) == false);
    CHECK(trace({0, 0, 0.1}, {1, 0, 0}) == false);
    // Coincident masks: the lower source wins whichever was submitted first.
    StaticArray<renderer::AnalyticSurface, 2> twins{{surface, surface}};
    twins[0].SourceId = 9;
    twins[1].SourceId = 4;
    REQUIRE(renderer::TryTraceAnalyticSurfaces({twins.GetData(), 2}, {0, 0, 1}, {0, 0, -1}, 0, 10, hit) == true);
    CHECK(hit.SourceId == 4);
}

TEST_CASE("Turning a mask round keeps its edges and opaque sides in place", "[renderer][planar-mask]")
{
    // The double slit is symmetric, so a mirror, and half a turn about Y, map it to itself with the edges reversed.
    const renderer::AnalyticSurface surface = MakeSkewedMask(testing::BENCH_DOUBLE_SLIT, false);
    renderer::AnalyticSurface mirrored = surface;
    mirrored.ShapeToWorld.Columns[0] = surface.ShapeToWorld.Columns[0] * -1.0F;
    renderer::AnalyticSurface turned = mirrored;
    turned.ShapeToWorld.Columns[2] = surface.ShapeToWorld.Columns[2] * -1.0F;
    const uint32 count = renderer::GetAnalyticEdgeCount(surface);
    REQUIRE(count == renderer::MAX_ANALYTIC_EDGES);
    for (const renderer::AnalyticSurface& reversed : {mirrored, turned})
    {
        for (uint32 index = 0; index < count; ++index)
        {
            renderer::AnalyticEdge first;
            renderer::AnalyticEdge second;
            REQUIRE(renderer::TryGetAnalyticEdge({&surface, 1}, 0, index, first) == true);
            REQUIRE(renderer::TryGetAnalyticEdge({&reversed, 1}, 0, count - 1 - index, second) == true);
            CHECK(MeasureLength(first.PointWorld - second.PointWorld) < TOLERANCE_WORLD);
            CHECK(MeasureLength(first.OpaqueSideWorld - second.OpaqueSideWorld) < TOLERANCE_WORLD);
        }
    }
    renderer::AnalyticEdge unchanged;
    CHECK(renderer::TryGetAnalyticEdge({&surface, 1}, 0, count, unchanged) == false);
    CHECK(renderer::TryGetAnalyticEdge({&surface, 1}, 1, 0, unchanged) == false);
    CHECK(unchanged.Index == renderer::INVALID_ANALYTIC_SURFACE);
}

TEST_CASE("Only a segment that ends on an edge ignores the screen that owns it", "[renderer][planar-mask]")
{
    constexpr float64 MARGIN_WORLD = 1e-5;
    // The mask, and an unrelated half-plane over x >= 0.3 between it and the receivers.
    StaticArray<renderer::AnalyticSurface, 2> surfaces{
        {{1, AnalyticSurfaceKind::PlanarMask, {}, 0, testing::BENCH_DOUBLE_SLIT},
         {2, AnalyticSurfaceKind::HalfPlane, {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {0.3F, 0, -0.5F}}}}};
    const math::Vector3d lightWorld{0, 0, 0.5};
    const auto isBlocked = [&](math::Vector3d begin, math::Vector3d end, const renderer::AnalyticEdge* ownedOrNull) {
        return renderer::IsAnalyticScreenSegmentBlocked({surfaces.GetData(), surfaces.GetSize()},
                                                        MakeSegment(begin, end, MARGIN_WORLD),
                                                        ownedOrNull);
    };
    for (uint32 index = 0; index < renderer::MAX_ANALYTIC_EDGES; ++index)
    {
        CAPTURE(index);
        renderer::AnalyticEdge edge;
        REQUIRE(renderer::TryGetAnalyticEdge({surfaces.GetData(), surfaces.GetSize()}, 0, index, edge) == true);
        // Both legs of the edge's path, in either direction, whatever the mask covers beside the edge.
        CHECK(isBlocked(lightWorld, edge.PointWorld, &edge) == false);
        CHECK(isBlocked(edge.PointWorld, lightWorld, &edge) == false);
        CHECK(isBlocked(edge.PointWorld, {0, 0, -1}, &edge) == false);
        // The unrelated screen still blocks the leg to a receiver behind it.
        CHECK(isBlocked(edge.PointWorld, {2, 0, -1}, &edge) == true);
        // Naming an owner does not open the mask to a segment that crosses it: through the strip, then an opening.
        CHECK(isBlocked(lightWorld, {0, 0, -1}, &edge) == true);
        CHECK(isBlocked(lightWorld, {0.3, 0, -1}, &edge) == false);
    }
    CHECK(isBlocked(lightWorld, {0, 0, -1}, nullptr) == true);
    CHECK(isBlocked(lightWorld, {-0.3, 0, -1}, nullptr) == false);
    // Spheres and planes are no screens.
    surfaces[0] = {1, AnalyticSurfaceKind::Plane, {}};
    CHECK(isBlocked(lightWorld, {0, 0, -1}, nullptr) == false);
    CHECK(renderer::GetAnalyticEdgeCount(surfaces[0]) == 0);
}

TEST_CASE("A slit mask and two half-planes give one field", "[renderer][planar-mask][virtual-detector]")
{
    constexpr uint32 COLUMNS = 61;
    constexpr float64 FIELD_TOLERANCE = 1e-9;
    DetectorBench mask;
    MakeRow(mask, COLUMNS, 0.8F);
    mask.Light.Position = {0.01F, 0.1F, 0.5F};
    mask.AddMask(testing::BENCH_SINGLE_SLIT, {});
    DetectorBench halves;
    MakeRow(halves, COLUMNS, 0.8F);
    halves.Light.Position = mask.Light.Position;
    halves.AddSurface(AnalyticSurfaceKind::HalfPlane, {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {0.025F, 0, 0}});
    halves.AddSurface(AnalyticSurfaceKind::HalfPlane, {{{-1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {-0.025F, 0, 0}});
    const Array<VirtualDetectorCell> actual = mask.Measure();
    const Array<VirtualDetectorCell> expected = halves.Measure();
    uint32 visible = 0;
    for (usize index = 0; index < actual.GetSize(); ++index)
    {
        CAPTURE(index, actual[index].Status);
        REQUIRE(actual[index].Status == VirtualDetectorStatus::Measured);
        CHECK(actual[index].IsDirectVisible == expected[index].IsDirectVisible);
        CHECK(MeasureDistance(actual[index].Field, expected[index].Field) < FIELD_TOLERANCE);
        visible += actual[index].IsDirectVisible == true ? 1 : 0;
    }
    CHECK(visible > 0);
    CHECK(visible < COLUMNS);
}

TEST_CASE("A double slit lights two bands and shades its centre", "[renderer][planar-mask][virtual-detector]")
{
    // The light is 0.5 m before the mask and the detector 1 m behind it, so a cell sees the mask at a third of its x.
    constexpr uint32 COLUMNS = 81;
    for (const bool isSkewed : {false, true})
    {
        DetectorBench bench;
        MakeRow(bench, COLUMNS, 0.9F);
        bench.AddMask(testing::BENCH_DOUBLE_SLIT, {});
        if (isSkewed == true)
        {
            testing::MoveBench(bench, testing::MakeSkewedBenchFrame());
        }
        uint32 visible = 0;
        const Array<VirtualDetectorCell> cells = bench.Measure();
        for (uint32 column = 0; column < COLUMNS; ++column)
        {
            const float64 pierce = math::Abs(0.9 * ((column + 0.5) / COLUMNS - 0.5) / 3);
            CAPTURE(isSkewed, column, pierce, cells[column].Status);
            REQUIRE(cells[column].Status == VirtualDetectorStatus::Measured);
            CHECK(cells[column].IsDirectVisible == (pierce > 0.08 && pierce < 0.12));
            visible += cells[column].IsDirectVisible == true ? 1 : 0;
        }
        CHECK(visible > 0);
        CHECK(cells[COLUMNS / 2].IsDirectVisible == false);
        CHECK(cells[COLUMNS / 2].RelativePower > 0);
    }
}

TEST_CASE("The field behind two openings is the coherent sum of Fresnel-Kirchhoff slits",
          "[renderer][planar-mask][virtual-detector][wave-analytic]")
{
    // The control keeps only the quadratic phase of each path. What it drops falls as the bench grows at fixed Fresnel
    // numbers, so the distance is long: at 50 m with half these openings the fields differ by up to 0.028.
    constexpr float32 DISTANCE_WORLD = 200;
    constexpr float64 PARAXIAL_TOLERANCE = 0.01;
    constexpr PlanarMask MASK =
    {
        .OpeningCount = 2,
        .Openings = {{-5, -2}, {2, 5}},
    };
    DetectorBench bench;
    MakeRow(bench, 41, 16);
    bench.AddMask(MASK, {});
    bench.Light.Position = {0, 0, DISTANCE_WORLD};
    bench.Detector.CenterWorld = {0, 0, -DISTANCE_WORLD};
    const float64 scale =
        math::Sqrt(4 / (static_cast<float64>(bench.Detector.WavelengthWorld) * static_cast<float64>(DISTANCE_WORLD)));
    for (const VirtualDetectorCell& cell : bench.Measure())
    {
        const float64 pierceWorld = 0.5 * cell.PositionWorld.X;
        WaveField expected;
        for (const renderer::PlanarMaskOpening& opening : MASK.Openings)
        {
            const WaveField low =
                wave_test::EvaluateFresnelEdge((static_cast<float64>(opening.BeginLocal) - pierceWorld) * scale);
            const WaveField high =
                wave_test::EvaluateFresnelEdge((static_cast<float64>(opening.EndLocal) - pierceWorld) * scale);
            expected.Real += low.Real - high.Real;
            expected.Imaginary += low.Imaginary - high.Imaginary;
        }
        CAPTURE(cell.PositionWorld.X, cell.Status, cell.Field.Real, cell.Field.Imaginary);
        REQUIRE(cell.Status == VirtualDetectorStatus::Measured);
        CHECK(MeasureDistance(cell.Field, expected) < PARAXIAL_TOLERANCE);
    }
}

TEST_CASE("Detector cells tile the window, and every point of it has one cell",
          "[renderer][planar-mask][virtual-detector]")
{
    constexpr uint32 COLUMNS = 7;
    constexpr uint32 ROWS = 3;
    DetectorBench bench;
    bench.Detector.Columns = COLUMNS;
    bench.Detector.Rows = ROWS;
    bench.Detector.WidthWorld = 1.4F;
    bench.Detector.HeightWorld = 0.3F;
    testing::MoveBench(bench, testing::MakeSkewedBenchFrame());
    const renderer::VirtualDetector& detector = bench.Detector;
    const math::Vector3d normalWorld = math::Cross(ToDouble(detector.AxisXWorld), ToDouble(detector.AxisYWorld));
    float64 areaWorld = 0;
    for (uint32 cell = 0; cell < COLUMNS * ROWS; ++cell)
    {
        const renderer::VirtualDetectorFootprint footprint = renderer::GetVirtualDetectorCellFootprint(detector, cell);
        areaWorld += footprint.AreaWorld;
        const float64 crossWorld = MeasureLength(math::Cross(footprint.HalfAxisXWorld, footprint.HalfAxisYWorld));
        CHECK(math::Abs(4 * crossWorld - footprint.AreaWorld) < TOLERANCE_WORLD);
        // The centre, and points just inside each corner.
        for (const renderer::VirtualDetectorWindowPosition offset : {renderer::VirtualDetectorWindowPosition{0, 0},
                                                                     {-0.99, -0.99},
                                                                     {0.99, -0.99},
                                                                     {-0.99, 0.99},
                                                                     {0.99, 0.99}})
        {
            const math::Vector3d pointWorld =
                footprint.CenterWorld + footprint.HalfAxisXWorld * offset.X + footprint.HalfAxisYWorld * offset.Y;
            CAPTURE(cell, offset.X, offset.Y);
            uint32 found = ~uint32{0};
            CHECK(renderer::TryFindVirtualDetectorCell(detector,
                                                       renderer::GetVirtualDetectorWindowPosition(detector, pointWorld),
                                                       found) == true);
            CHECK(found == cell);
            // From both sides.
            for (const float64 side : {2.0, -2.0})
            {
                renderer::VirtualDetectorPlaneHit hit;
                REQUIRE(renderer::TryIntersectVirtualDetectorPlane(detector,
                                                                   pointWorld + normalWorld * side,
                                                                   normalWorld * (side > 0 ? -1.0 : 1.0),
                                                                   hit) == true);
                CHECK(math::Abs(hit.DistanceWorld - 2) < TOLERANCE_WORLD);
                CHECK(renderer::TryFindVirtualDetectorCell(detector, hit.Window, found) == true);
                CHECK(found == cell);
            }
        }
    }
    CHECK(math::Abs(areaWorld - 1.4 * 0.3) < TOLERANCE_WORLD);
    // The window is half-open, and a ray in its plane or away from it never meets it.
    uint32 cell = 5;
    CHECK(renderer::TryFindVirtualDetectorCell(detector, {0, 0}, cell) == true);
    CHECK(cell == 0);
    CHECK(renderer::TryFindVirtualDetectorCell(detector, {1, 0.5}, cell) == false);
    CHECK(renderer::TryFindVirtualDetectorCell(detector, {0.5, 1}, cell) == false);
    CHECK(renderer::TryFindVirtualDetectorCell(detector, {-1e-9, 0.5}, cell) == false);
    CHECK(renderer::TryFindVirtualDetectorCell(detector, {std::numeric_limits<float64>::quiet_NaN(), 0.5}, cell) ==
          false);
    CHECK(cell == 0);
    bench.Detector.AxisXWorld = {1, 0, 0};
    bench.Detector.AxisYWorld = {0, 1, 0};
    bench.Detector.CenterWorld = {0, 0, -1};
    renderer::VirtualDetectorPlaneHit hit;
    CHECK(renderer::TryIntersectVirtualDetectorPlane(bench.Detector, {0, 0, -1}, {1, 0, 0}, hit) == false);
    CHECK(renderer::TryIntersectVirtualDetectorPlane(bench.Detector, {0, 0, 0}, {0, 0, 1}, hit) == false);
}

TEST_CASE("Scene preparation names a refused mask and its opening", "[renderer][planar-mask]")
{
    using Error = renderer::PlanarMaskError;
    DetectorBench bench;
    bench.AddMask(testing::BENCH_DOUBLE_SLIT, {});
    // The bench's surfaces use the default material, so give this one a table entry.
    const renderer::SceneShaderMaterial material;
    bench.Surfaces[0].MaterialIndex = 0;
    PlanarMask& mask = bench.Surfaces[0].Mask;
    Error expected = Error::None;
    uint32 opening = 1;
    SECTION("Valid") {}
    SECTION("Inverted")
    {
        mask.Openings[1] = {0.12F, 0.08F};
        expected = Error::Inverted;
    }
    SECTION("Overlapping")
    {
        mask.Openings[1].BeginLocal = -0.1F;
        expected = Error::Overlapping;
    }
    SECTION("Touching")
    {
        mask.Openings[1].BeginLocal = mask.Openings[0].EndLocal;
        expected = Error::Touching;
    }
    SECTION("Not finite")
    {
        mask.Openings[1].EndLocal = std::numeric_limits<float32>::infinity();
        expected = Error::Coordinate;
    }
    SECTION("Over budget")
    {
        mask.OpeningCount = renderer::MAX_PLANAR_MASK_OPENINGS + 1;
        expected = Error::OpeningCount;
        opening = 0;
    }
    renderer::SceneShaderDiagnostics diagnostics;
    renderer::RenderGraphSceneDescription scene = bench.Describe();
    scene.Inputs.Materials = {&material, 1};
    scene.DiagnosticsOrNull = &diagnostics;
    renderer::ReferenceCaptureDescription camera;
    camera.OrthographicCamera = true;
    core::UniquePtr<renderer::internal::ReferenceJob> job;
    const rhi::RasterStatus status =
        renderer::internal::BuildMaterialGraphRayScene(scene, camera, testing::BENCH_SCENE_BYTES, job);
    CHECK(diagnostics.MaskError == expected);
    if (expected == Error::None)
    {
        CHECK(status == rhi::RasterStatus::Ready);
        return;
    }
    CHECK(status == rhi::RasterStatus::InvalidDescription);
    CHECK(diagnostics.AnalyticError == renderer::AnalyticSurfaceError::Mask);
    CHECK(diagnostics.ErrorOpening == opening);
    CHECK(diagnostics.ErrorSourceId == testing::BENCH_FIRST_SURFACE_ID);
    CHECK(renderer::DescribePlanarMaskError(expected)[0] != '\0');
    // An invalid mask stops no ray and has no edge.
    CHECK(renderer::GetAnalyticEdgeCount(bench.Surfaces[0]) == 0);
}

TEST_CASE("Editable opaque strips and repeated cuts publish identical local screen queries",
          "[renderer][planar-mask][planar-csg]")
{
    for (const bool isCut : {false, true})
    {
        CAPTURE(isCut);
        renderer::AnalyticSurface surface{1, AnalyticSurfaceKind::PlanarMask, {}, 0, {}};
        REQUIRE(ludus::testing::screens::BuildDoubleSlit(isCut, surface.Mask) == true);
        const format::PlanarMaskBoundaries expected = format::GetPlanarMaskBoundaries(testing::BENCH_DOUBLE_SLIT);
        REQUIRE(renderer::GetAnalyticEdgeCount(surface) == expected.Count);
        for (uint32 index = 0; index < expected.Count; ++index)
        {
            const float64 x = static_cast<float64>(expected.ValuesLocal[index]);
            renderer::AnalyticEdge edge;
            REQUIRE(renderer::TryGetAnalyticEdge({&surface, 1}, 0, index, edge) == true);
            CHECK(edge.PointWorld.X == x);
            CHECK(edge.OpaqueSideWorld.X == (index % 2 == 0 ? -1 : 1));
            renderer::AnalyticSurfaceHit hit;
            CHECK(renderer::TryTraceAnalyticSurfaces({&surface, 1}, {x, 0, 1}, {0, 0, -1}, 0, 2, hit) == true);
            CHECK(renderer::TryTraceAnalyticSurfaces({&surface, 1}, {x, 0, 0}, {0, 1, 0}, 0, 2, hit) == false);
            // Approach the rim at grazing incidence, with no displacement across the opening.
            const math::Vector3d direction{0, 1, -1e-8};
            CHECK(renderer::TryTraceAnalyticSurfaces({&surface, 1}, {x, 0, 1e-8}, direction, 0, 2, hit) == true);
        }
    }
}

TEST_CASE("Screen packing rejects unrepresentable generations and retains the last mask",
          "[renderer][planar-mask][planar-csg]")
{
    using namespace ludus::testing::screens;
    using Status = geometry::GeometryStatus;
    StaticArray<Node, CUT_NODES> nodes = CUT_SCREEN;
    geometry::PlanarConstruction input =
    {
        .Nodes = {nodes.GetData(), nodes.GetSize()},
        .Root = CUT_NODES - 1,
        .MaxBytes = REGION_BYTES,
        .IsStrictSlitScreen = true,
    };
    PlanarMask mask;
    REQUIRE(renderer::TryBuildPlanarMask(input, mask) == Status::Success);
    const auto reject = [&](Status expected) {
        geometry::GeometryDiagnostic diagnostic;
        CHECK(renderer::TryBuildPlanarMask(input, mask, &diagnostic) == expected);
        CHECK(diagnostic.Code == expected);
        REQUIRE(mask.OpeningCount == 2);
        CHECK(mask.Flags == 0);
        CHECK(mask.Openings[0].BeginLocal == -0.12F);
        CHECK(mask.Openings[1].EndLocal == 0.12F);
    };
    input.MaxBytes = 1;
    reject(Status::BudgetExceeded);
    input.MaxBytes = REGION_BYTES;
    nodes[2].Count = 3;
    reject(Status::CapacityExceeded);
    nodes[2].Count = 2;
    nodes[2].Pitch = nodes[1].Width;
    reject(Status::InvalidDomain);
    nodes[2].Pitch = 0.2;
    nodes[1].CentreU = 100;
    nodes[1].Width = 1e-8;
    reject(Status::UnsupportedPrecision);
    nodes[1].Width = 0.04;
    nodes[1].CentreU = 1000001;
    reject(Status::OutOfRange);
    input.IsStrictSlitScreen = false;
    input.Root = 0;
    reject(Status::UnsupportedRepresentation);
    nodes[3].Second = 0;
    input.Root = 3;
    reject(Status::UnsupportedRepresentation);
    input.Root = 1;
    nodes[1].CentreU = 0;
    REQUIRE(renderer::TryBuildPlanarMask(input, mask) == Status::Success);
    CHECK(mask.Flags == (format::PLANAR_MASK_OPEN_BELOW | format::PLANAR_MASK_OPEN_ABOVE));
    CHECK(mask.Openings[0].EndLocal == -0.02F);
    CHECK(mask.Openings[1].BeginLocal == 0.02F);
}

TEST_CASE("A rectangular opening has finite opaque rims and no hidden operands", "[renderer][planar-mask][contour]")
{
    renderer::AnalyticSurface screen{ .SourceId = 1, .Kind = AnalyticSurfaceKind::PlanarMask };
    const BorrowedView<const renderer::AnalyticSurface> single{&screen, 1};
    const auto probe = [&](float64 x, float64 y, bool isBlocked) {
        CAPTURE(x, y);
        const renderer::AnalyticScreenSegment ray =
        {
            .OriginWorld = {x, y, -1},
            .DirectionWorld = {0, 0, 1},
            .MaxDistanceWorld = 2,
        };
        renderer::AnalyticSurfaceHit hit;
        CHECK(renderer::TryTraceAnalyticSurfaces(single, ray.OriginWorld, ray.DirectionWorld, 0, 2, hit) == isBlocked);
        CHECK(renderer::IsAnalyticScreenSegmentBlocked(single, ray) == isBlocked);
        if (isBlocked == true)
        {
            CHECK(hit.SourceId == screen.SourceId);
            CHECK(hit.DistanceWorld == 1);
            CHECK(hit.IsFrontFace == (screen.ShapeToWorld.Columns[2].Z < 0));
        }
    };
    for (const bool isPlate : {false, true})
    {
        REQUIRE(ludus::testing::screens::BuildRectangle(isPlate, screen.Mask) == true);
        REQUIRE(screen.Mask.SegmentCount == (isPlate == true ? 8U : 4U));
        CHECK(renderer::GetAnalyticEdgeCount(screen) == 0);
        for (const float32 normal : {-1.0F, 1.0F})
        {
            screen.ShapeToWorld.Columns[2].Z = normal;
            for (const float64 u : {-1.0, 1.0})
            {
                for (const float64 v : {-1.0, 1.0})
                {
                    const float64 rimU = u * static_cast<float64>(0.05F);
                    const float64 rimV = v * static_cast<float64>(0.03F);
                    probe(0, 0, false);
                    probe(u * 149 / 3000, v * 89 / 3000, false);
                    probe(rimU, 0, true);
                    probe(0, rimV, true);
                    probe(rimU, rimV, true);
                    probe(u * 151 / 3000, 0, true);
                    probe(0, v * 91 / 3000, true);
                    probe(u * 0.11, 0, isPlate == false);
                    probe(0, v * 0.08, isPlate == false);
                }
            }
        }
    }
    // A finite edge only owns its own span. An unrelated screen on the leg still blocks.
    REQUIRE(ludus::testing::screens::BuildRectangle(false, screen.Mask) == true);
    renderer::AnalyticEdge edge;
    REQUIRE(renderer::TryGetContourEdge(single, { .SurfaceIndex = 0, .SegmentIndex = 0 }, edge) == true);
    REQUIRE(edge.LengthWorld > 0);
    renderer::AnalyticScreenSegment leg =
    {
        .OriginWorld = edge.PointWorld,
        .DirectionWorld = {0, 0, 1},
        .MaxDistanceWorld = 1,
    };
    CHECK(renderer::IsAnalyticScreenSegmentBlocked(single, leg) == true);
    CHECK(renderer::IsAnalyticScreenSegmentBlocked(single, leg, &edge) == false);
    constexpr usize SURFACE_COUNT = 2;
    StaticArray<renderer::AnalyticSurface, SURFACE_COUNT> surfaces{{screen, screen}};
    surfaces[1].SourceId = 2;
    surfaces[1].ShapeToWorld.Translation.Z = 0.5F;
    const BorrowedView<const renderer::AnalyticSurface> both{surfaces.GetData(), SURFACE_COUNT};
    CHECK(renderer::IsAnalyticScreenSegmentBlocked(both, leg, &edge) == true);
    renderer::AnalyticEdge other;
    REQUIRE(renderer::TryGetContourEdge(both, { .SurfaceIndex = 1, .SegmentIndex = 2 }, other) == true);
    CHECK(other.SourceId == surfaces[1].SourceId);
    CHECK(other.Index == 1);
    CHECK(other.BoundaryId == 2);
    CHECK(renderer::TryGetContourEdge(both, { .SurfaceIndex = 2, .SegmentIndex = 1 }, other) == false);
    CHECK(other.SourceId == surfaces[1].SourceId);
    leg.OriginWorld = edge.PointWorld - edge.TangentWorld * edge.LengthWorld;
    CHECK(renderer::IsAnalyticScreenSegmentBlocked(single, leg, &edge) == true);
}

TEST_CASE("Rotating a cutter exchanges extents and overlapping cuts expose only surviving sides",
          "[renderer][planar-mask][contour]")
{
    using Operation = geometry::PlanarOperation;
    constexpr usize NODE_COUNT = 5;
    StaticArray<geometry::PlanarNode, NODE_COUNT> nodes = {{
        { .Id = 1, .Operation = Operation::Plane },
        { .Id = 2, .Operation = Operation::Rectangle, .Width = 0.1, .Height = 0.06 },
        { .Id = 3, .Operation = Operation::Difference, .First = 0, .Second = 1 },
        { .Id = 4, .Operation = Operation::Rectangle, .CentreU = 0.05, .Width = 0.04, .Height = 0.02 },
        { .Id = 5, .Operation = Operation::Difference, .First = 2, .Second = 3 },
    }};
    geometry::PlanarConstruction input =
    {
        .Nodes = {nodes.GetData(), NODE_COUNT},
        .Root = NODE_COUNT - 1,
        .MaxBytes = REGION_BYTES,
    };
    renderer::AnalyticSurface screen;
    screen.Kind = AnalyticSurfaceKind::PlanarMask;
    screen.SourceId = 1;
    const auto isBlocked = [&](float64 x, float64 y) {
        const renderer::AnalyticScreenSegment segment =
        {
            .OriginWorld = {x, y, -1},
            .DirectionWorld = {0, 0, 1},
            .MaxDistanceWorld = 2,
        };
        return renderer::IsAnalyticScreenSegmentBlocked({&screen, 1}, segment);
    };
    REQUIRE(renderer::TryBuildContourMask(input, screen.Mask) == geometry::GeometryStatus::Success);
    CHECK(screen.Mask.SegmentCount == 8);
    CHECK(isBlocked(0.05, 0) == false);
    CHECK(isBlocked(0.06, 0) == false);
    CHECK(isBlocked(0.06, 0.02) == true);
    nodes[3].CentreU = 0.07;
    nodes[3].CentreV = 0.04;
    CHECK(renderer::TryBuildContourMask(input, screen.Mask) != geometry::GeometryStatus::Success);
    CHECK(screen.Mask.SegmentCount == 8);
    input.Nodes = {nodes.GetData(), 3};
    input.Root = 2;
    nodes[1].RotationRadians = math::DegreesToRadians(90.0);
    REQUIRE(renderer::TryBuildContourMask(input, screen.Mask) == geometry::GeometryStatus::Success);
    CHECK(isBlocked(0.04, 0) == true);
    CHECK(isBlocked(0, 0.04) == false);
}
