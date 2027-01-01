#include "virtual_detector_bench.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/optical_slice.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace testing = renderer::testing;
using renderer::OpticalIntegration;
using renderer::OpticalOwnership;
using renderer::OpticalPower;
using renderer::OpticalSliceDraw;
using renderer::OpticalSliceStatus;
using Status = ludus::graphics::rhi::RasterStatus;

namespace
{
void MakeBench(testing::DetectorBench& outBench)
{
    outBench.AddSurface(renderer::AnalyticSurfaceKind::HalfPlane, {});
    outBench.Light.Kind = renderer::LightKind::Point;
    outBench.Light.Position = {0, 0, 0.5F};
    outBench.Detector.Geometry = renderer::VirtualDetectorGeometry::BlockOnly;
    // A mesh on the lit side between source and screen. Some direct and source-to-edge paths meet it.
    outBench.AddQuad({-0.035F, 0, 0.25F}, {0.01F, 0, 0}, {0, 0.025F, 0});
}
OpticalPower Measure(testing::DetectorBench& inoutBench, OpticalIntegration method)
{
    OpticalPower power;
    REQUIRE(renderer::MeasureOpticalPower(inoutBench.Describe(), testing::BENCH_SCENE_BYTES, method, power) ==
            Status::Ready);
    return power;
}
} // namespace

TEST_CASE("Knife-edge source roots replay the area subdensity including null mass", "[virtual-detector][optical-slice]")
{
    uint32 nulls = 0;
    uint32 negative = 0;
    for (uint32 index = 0; index < LUDUS_SLICE_DRAWS; ++index)
    {
        const renderer::OpticalSliceSeed seed{ .Index = index };
        const OpticalSliceDraw draw = renderer::DrawOpticalSlice(seed);
        if (draw.Status == OpticalSliceStatus::Null)
        {
            REQUIRE(draw.CrossingSeed >= 0.75);
            REQUIRE(draw.Density == 0);
            ++nulls;
            continue;
        }
        REQUIRE(draw.Status == OpticalSliceStatus::Sample);
        REQUIRE(renderer::DrawOpticalSlice(seed, 1).Status == OpticalSliceStatus::SolverFailure);
        REQUIRE(draw.BranchProbability == 0.5);
        REQUIRE(math::Abs(draw.OffsetWorld.X) == draw.RadiusWorld);
        negative += draw.OffsetWorld.X < 0 ? 1 : 0;
        const float64 radius = draw.RadiusWorld / LUDUS_SLICE_HALF_WIDTH_WORLD;
        REQUIRE(math::Abs(radius - radius * radius / 4 - draw.CrossingSeed) < 1e-9);
        const auto seedMap = [](float64 r) { return r - r * r / 4; };
        const float64 derivative = (seedMap(radius + 1e-5) - seedMap(radius - 1e-5)) / 2e-5;
        REQUIRE(math::Abs(draw.Jacobian * LUDUS_SLICE_HALF_WIDTH_WORLD * LUDUS_SLICE_HEIGHT_WORLD - derivative) < 1e-9);
        REQUIRE(renderer::EvaluateOpticalSliceDensity(draw.OffsetWorld) == draw.Density);
        REQUIRE(renderer::DrawOpticalSlice(seed).OffsetWorld == draw.OffsetWorld);
    }
    CHECK(math::Abs(static_cast<float64>(nulls) / LUDUS_SLICE_DRAWS - 0.25) < 0.02);
    CHECK(math::Abs(static_cast<float64>(negative) / (LUDUS_SLICE_DRAWS - nulls) - 0.5) < 0.025);
    float64 mass = 0;
    constexpr uint32 STRIPS = 1000;
    for (uint32 i = 0; i < STRIPS; ++i)
    {
        const float64 x = ((i + 0.5) * 2 / STRIPS - 1) * LUDUS_SLICE_HALF_WIDTH_WORLD;
        const float64 density = renderer::EvaluateOpticalSliceDensity({x, 0});
        REQUIRE(density > 0);
        mass += density * 2 * LUDUS_SLICE_HALF_WIDTH_WORLD * LUDUS_SLICE_HEIGHT_WORLD / STRIPS;
    }
    CHECK(math::Abs(mass - 0.75) < 1e-12);
    CHECK(renderer::EvaluateOpticalSliceDensity({1, 0}) == 0);
    CHECK(renderer::EvaluateOpticalSliceDensity({0, 1}) == 0);
}

TEST_CASE("Incoherent source preserves interference on a mixed bench", "[virtual-detector][optical-slice]")
{
    testing::DetectorBench bench;
    MakeBench(bench);
    const OpticalPower reference = Measure(bench, OpticalIntegration::Midpoint);
    CAPTURE(reference.Mean, reference.WithoutInterference);
    CHECK(math::Abs(reference.Mean - reference.WithoutInterference) > 0.03);
    for (const OpticalIntegration method : {OpticalIntegration::Slice, OpticalIntegration::Uniform})
    {
        const OpticalPower power = Measure(bench, method);
        const float64 error = math::Sqrt((power.SecondMoment - power.Mean * power.Mean) / (LUDUS_SLICE_DRAWS - 1));
        CAPTURE(method, power.Mean, error, power.Nulls);
        CHECK((power.Nulls > 0) == (method == OpticalIntegration::Slice));
        CHECK(math::Abs(power.Mean - reference.Mean) < 5 * error + 0.005);
        CHECK(math::Abs(power.WithoutInterference - reference.Mean) > 5 * error + 0.005);
    }
    OpticalPower rejected = reference;
    bench.Detector.Geometry = renderer::VirtualDetectorGeometry::Reject;
    CHECK(renderer::MeasureOpticalPower(bench.Describe(),
                                        testing::BENCH_SCENE_BYTES,
                                        OpticalIntegration::Slice,
                                        rejected) == Status::InvalidDescription);
    CHECK(rejected.Mean == reference.Mean);
    bench.MeshCount = 0;
    CHECK(math::Abs(Measure(bench, OpticalIntegration::Midpoint).Mean - reference.Mean) > 0.05);
    bench.Light.Kind = renderer::LightKind::Directional;
    CHECK(renderer::ValidateOpticalSlice(bench.MakeInputs()) == OpticalSliceStatus::UnsupportedDomain);
    bench.Light.Kind = renderer::LightKind::Point;
    bench.Detector.FootprintSamples = 2;
    CHECK(renderer::ValidateOpticalSlice(bench.MakeInputs()) == OpticalSliceStatus::UnsupportedDomain);
    bench.Detector.FootprintSamples = 1;
    bench.Surfaces[0].ShapeToWorld.Translation.X = 1;
    CHECK(renderer::ValidateOpticalSlice(bench.MakeInputs()) == OpticalSliceStatus::MissingMapping);
    CHECK(renderer::MeasureOpticalPower(bench.Describe(),
                                        testing::BENCH_SCENE_BYTES,
                                        OpticalIntegration::Slice,
                                        rejected) == Status::InvalidDescription);
}

TEST_CASE("Wave ownership excludes both direct-light strategies and refuses camera units",
          "[virtual-detector][optical-slice]")
{
    testing::DetectorBench bench;
    MakeBench(bench);
    const renderer::SceneShaderInputs& inputs = bench.MakeInputs();
    const renderer::OpticalConnection selected{bench.Light.SourceId, bench.Detector.SourceId, true, true};
    const renderer::OpticalRoutes camera{true, true, false};
    const renderer::OpticalRoutes wave{false, false, true};
    CHECK(renderer::CheckOpticalOwnership(inputs, selected, wave) == OpticalOwnership::IncompatibleUnits);
    CHECK(renderer::CheckOpticalOwnership(inputs, selected, {true, false, true}) == OpticalOwnership::Overlap);
    CHECK(renderer::CheckOpticalOwnership(inputs, selected, {false, true, true}) == OpticalOwnership::Overlap);
    CHECK(renderer::CheckOpticalOwnership(inputs, selected, {}) == OpticalOwnership::Gap);
    CHECK(renderer::CheckOpticalOwnership(inputs, selected, camera) == OpticalOwnership::WrongOwner);
    for (uint32 field = 0; field < 4; ++field)
    {
        renderer::OpticalConnection other = selected;
        other.Emitter += field == 0 ? 1 : 0;
        other.Receiver += field == 1 ? 1 : 0;
        other.IsCenter = field != 2;
        other.IsDirect = field != 3;
        CHECK(renderer::CheckOpticalOwnership(inputs, other, camera) == OpticalOwnership::Camera);
        CHECK(renderer::CheckOpticalOwnership(inputs, other, wave) == OpticalOwnership::WrongOwner);
        CHECK(renderer::CheckOpticalOwnership(inputs, other, {true, false, false}) == OpticalOwnership::Gap);
    }
    bench.Light.Position.X = 1;
    CHECK(renderer::CheckOpticalOwnership(inputs, selected, camera) == OpticalOwnership::Unsupported);
}

namespace
{
using Model = renderer::OpticalBoundaryModel;
using Admission = renderer::OpticalBoundaryStatus;
constexpr uint64 GENERATION = 11;
constexpr renderer::OpticalBoundary LINE{{testing::BENCH_FIRST_SURFACE_ID, GENERATION}, Model::AnalyticLine};
constexpr renderer::OpticalBoundary SEGMENT{{testing::BENCH_FIRST_MESH_ID, GENERATION}, Model::MeshSegment};
constexpr usize TRIANGLE = 3;

renderer::RenderGraphSceneDescription MakeScreen(testing::DetectorBench& inoutBench, bool isFinite)
{
    inoutBench.Light.Kind = renderer::LightKind::Point;
    inoutBench.Light.Position = {0, 0, 1};
    inoutBench.Detector.Geometry = renderer::VirtualDetectorGeometry::BlockOnly;
    if (isFinite == true)
    {
        inoutBench.Quads[0] = {{{0, -1, 0}, {0, 1, 0}, {1, 0, 0}, {}}};
        inoutBench.Meshes[0].Geometry = {inoutBench.Quads[0].GetData(),
                                         TRIANGLE,
                                         inoutBench.QuadIndices.GetData(),
                                         TRIANGLE};
        inoutBench.Items[0].SourceId = SEGMENT.Owner.SourceId;
        inoutBench.MeshCount = 1;
    }
    else
    {
        inoutBench.AddSurface(renderer::AnalyticSurfaceKind::HalfPlane, {});
    }
    renderer::RenderGraphSceneDescription scene = inoutBench.Describe();
    scene.SourceGeneration = GENERATION;
    return scene;
}

OpticalPower MeasureBound(const renderer::RenderGraphSceneDescription& scene,
                          renderer::OpticalBoundary boundary,
                          OpticalIntegration method,
                          uint32 key = LUDUS_SLICE_KEY)
{
    OpticalPower power;
    REQUIRE(renderer::MeasureBoundaryPower(scene, testing::BENCH_SCENE_BYTES, boundary, method, key, power) ==
            Status::Ready);
    return power;
}
} // namespace

TEST_CASE("Edge ownership survives index reversal but never crosses publications or tips", "[optical-slice]")
{
    testing::DetectorBench bench;
    renderer::RenderGraphSceneDescription scene = MakeScreen(bench, true);
    REQUIRE(renderer::ValidateOpticalBoundary(scene, SEGMENT) == Admission::Ready);
    const OpticalPower first = MeasureBound(scene, SEGMENT, OpticalIntegration::Midpoint);
    bench.QuadIndices[0] = 2;
    bench.QuadIndices[2] = 0;
    const OpticalPower reversed = MeasureBound(scene, SEGMENT, OpticalIntegration::Midpoint);
    CHECK(first.Mean == reversed.Mean);
    CHECK(first.Probe.Real == reversed.Probe.Real);
    CHECK(first.Probe.Imaginary == reversed.Probe.Imaginary);
    renderer::OpticalBoundary stale = SEGMENT;
    ++stale.Owner.SourceGeneration;
    CHECK(renderer::ValidateOpticalBoundary(scene, stale) == Admission::MissingOwner);
    CHECK(renderer::ValidateOpticalBoundary(scene, {SEGMENT.Owner, Model::FiniteTip}) == Admission::UnsupportedTip);
    bench.Items[1] = bench.Items[0];
    scene.Items = {bench.Items.GetData(), 2};
    CHECK(renderer::ValidateOpticalBoundary(scene, SEGMENT) == Admission::MissingOwner);
    scene.Items = {bench.Items.GetData(), 1};
    bench.Quads[0][0].Y = static_cast<float32>(-LUDUS_SLICE_HEIGHT_WORLD * 0.25);
    CHECK(renderer::ValidateOpticalBoundary(scene, SEGMENT) == Admission::UnsupportedTip);
    bench.Quads[0][0].Y = 0;
    CHECK(renderer::ValidateOpticalBoundary(scene, SEGMENT) == Admission::OutsideSegment);
    OpticalPower preserved;
    preserved.Mean = 1;
    CHECK(renderer::MeasureBoundaryPower(scene,
                                         testing::BENCH_SCENE_BYTES,
                                         SEGMENT,
                                         OpticalIntegration::Slice,
                                         LUDUS_SLICE_KEY,
                                         preserved) == Status::InvalidDescription);
    CHECK(preserved.Mean == 1);
    testing::DetectorBench line;
    const renderer::RenderGraphSceneDescription infinite = MakeScreen(line, false);
    line.Detector.CenterWorld.Y = 4;
    CHECK(renderer::ValidateOpticalBoundary(infinite, LINE) == Admission::Ready);
    CHECK(renderer::ValidateOpticalBoundary(infinite, SEGMENT) == Admission::MissingOwner);
}

TEST_CASE("Both edge maps replay the same proposal and coherent connection inside the segment", "[optical-slice]")
{
    testing::DetectorBench line;
    testing::DetectorBench segment;
    const renderer::RenderGraphSceneDescription infinite = MakeScreen(line, false);
    const renderer::RenderGraphSceneDescription finite = MakeScreen(segment, true);
    const OpticalPower reference = MeasureBound(infinite, LINE, OpticalIntegration::Midpoint);
    constexpr float64 MATCH = 1e-10;
    constexpr float64 QUADRATURE_ERROR = 0.005;
    constexpr float64 STANDARD_ERRORS = 5;
    constexpr uint32 INDEPENDENT_KEY = 4711;
    CHECK(math::Abs(reference.Mean - reference.WithoutInterference) > QUADRATURE_ERROR);
    for (const OpticalIntegration method :
         {OpticalIntegration::Midpoint, OpticalIntegration::Uniform, OpticalIntegration::Slice})
    {
        for (const uint32 key : {LUDUS_SLICE_KEY, INDEPENDENT_KEY})
        {
            CAPTURE(method, key);
            const OpticalPower unbounded = MeasureBound(infinite, LINE, method, key);
            const OpticalPower bounded = MeasureBound(finite, SEGMENT, method, key);
            CHECK(unbounded.Nulls == bounded.Nulls);
            CHECK((bounded.Nulls != 0) == (method == OpticalIntegration::Slice));
            CHECK(math::Abs(unbounded.Mean - bounded.Mean) < MATCH);
            CHECK(math::Abs(unbounded.SecondMoment - bounded.SecondMoment) < MATCH);
            CHECK(math::Abs(unbounded.Probe.Real - bounded.Probe.Real) < MATCH);
            CHECK(math::Abs(unbounded.Probe.Imaginary - bounded.Probe.Imaginary) < MATCH);
            CHECK(math::Abs(unbounded.WithoutInterference - bounded.WithoutInterference) < MATCH);
            const float64 error =
                math::Sqrt((bounded.SecondMoment - bounded.Mean * bounded.Mean) / (LUDUS_SLICE_DRAWS - 1));
            CAPTURE(bounded.Mean, reference.Mean, error);
            CHECK(math::Abs(bounded.Mean - reference.Mean) <= QUADRATURE_ERROR + STANDARD_ERRORS * error);
        }
    }
}

TEST_CASE("Excluding a Field from diffraction keeps incident and outgoing shadows", "[optical-slice]")
{
    for (const bool isFinite : {false, true})
    {
        testing::DetectorBench bench;
        renderer::RenderGraphSceneDescription scene = MakeScreen(bench, isFinite);
        const renderer::OpticalBoundary boundary = isFinite == true ? SEGMENT : LINE;
        renderer::BoundedField field;
        field.SourceId = 4711;
        field.HalfExtent = {0.125F, 0.125F, 0.01F};
        field.FieldToWorld.Translation.Z = 0.5F;
        scene.Inputs.Fields = {&field, 1};
        const Admission missing = renderer::ValidateOpticalBoundary(scene, boundary);
        REQUIRE(missing == Admission::MissingFieldBoundary);
        CHECK(renderer::DescribeOpticalBoundary(missing).find("Field -> enumerate edges") != std::string_view::npos);
        const renderer::BoundedFieldRay ray{{0, 0, 0}, {0, 0, 1}, 0, 1};
        REQUIRE(renderer::TestBoundedFieldVisibility(scene.Inputs.Fields, ray) == renderer::BoundedFieldStatus::Hit);
        field.IsBoundaryExcluded = true;
        REQUIRE(renderer::TestBoundedFieldVisibility(scene.Inputs.Fields, ray) == renderer::BoundedFieldStatus::Hit);
        REQUIRE(renderer::ValidateOpticalBoundary(scene, boundary) == Admission::Ready);
        CHECK(renderer::ValidateOpticalSlice(scene.Inputs) == OpticalSliceStatus::UnsupportedDomain);
        CHECK(MeasureBound(scene, boundary, OpticalIntegration::Midpoint).Mean == 0);
        field.FieldToWorld.Translation.Z = -0.5F;
        CHECK(MeasureBound(scene, boundary, OpticalIntegration::Midpoint).Mean == 0);
        // Midpoint draw zero is lit. Clip only one edge leg at a time, leaving its direct ray clear.
        field.HalfExtent.X = 0.002F;
        for (const math::Vector3 centerWorld : {math::Vector3{0, 0, -0.5F}, math::Vector3{-0.03125F, 0, 0.5F}})
        {
            field.FieldToWorld.Translation = centerWorld;
            const OpticalPower direct = MeasureBound(scene, boundary, OpticalIntegration::Midpoint);
            CHECK(direct.Probe.Real == 1);
            CHECK(direct.Probe.Imaginary == 0);
        }
        field.FieldToWorld.Translation.X = 1;
        const OpticalPower clear = MeasureBound(scene, boundary, OpticalIntegration::Midpoint);
        CHECK(clear.Mean > 0);
        CHECK(math::Abs(clear.Probe.Imaginary) > 0);
    }
}
