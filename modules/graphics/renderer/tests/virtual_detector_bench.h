#pragma once

// An optical bench for the virtual detector's tests (issue 3689): analytic half-planes and other surfaces, one light,
// a detector and optional mesh blockers. The CPU tests measure it and the GPU parity test submits it. Test-only.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

#include <catch2/catch_test_macros.hpp>

namespace ludus::graphics::renderer::testing
{
using namespace foundation;
/// The wavelength of the wave-optics tests, in metres.
inline constexpr float32 BENCH_WAVELENGTH_WORLD = 0.005F;
inline constexpr usize BENCH_SCENE_BYTES = usize{4} * 1024 * 1024;
inline constexpr uint64 BENCH_DETECTOR_ID = 900;
inline constexpr uint64 BENCH_LIGHT_ID = 700;
inline constexpr uint64 BENCH_FIRST_SURFACE_ID = 100;
inline constexpr uint64 BENCH_FIRST_MESH_ID = 500;
inline constexpr usize BENCH_QUAD_VERTICES = 4;
inline constexpr usize BENCH_QUAD_INDICES = 6;
inline constexpr usize BENCH_MAX_SURFACES = 8;
inline constexpr usize BENCH_MAX_MESHES = 4;

/// The world frame of a bench: a rigid motion, or one with uneven positive scales and a mirror.
using BenchFrame = math::Affine3;
/// Borrowed by the description it makes; neither copyable nor movable.
struct DetectorBench final
{
    using Quad = StaticArray<math::Vector3, BENCH_QUAD_VERTICES>;
    // The constructor and AddSurface set every kind.
    // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization)
    StaticArray<AnalyticSurface, BENCH_MAX_SURFACES> Surfaces{};
    usize SurfaceCount = 0;
    StaticArray<Quad, BENCH_MAX_MESHES> Quads{};
    StaticArray<uint32, BENCH_QUAD_INDICES> QuadIndices{{0, 1, 2, 0, 2, 3}};
    StaticArray<RenderGraphMesh, BENCH_MAX_MESHES> Meshes{};
    StaticArray<RenderGraphItem, BENCH_MAX_MESHES> Items{};
    usize MeshCount = 0;
    DirectLight Light;
    VirtualDetector Detector;
    SceneShaderInputs Inputs;

    DetectorBench()
    {
        Light.SourceId = BENCH_LIGHT_ID;
        Light.Kind = LightKind::Directional;
        Light.Direction = {0, 0, -1};
        Detector.SourceId = BENCH_DETECTOR_ID;
        Detector.CenterWorld = {0, 0, -1};
        Detector.WavelengthWorld = BENCH_WAVELENGTH_WORLD;
    }
    DetectorBench(const DetectorBench&) = delete;
    DetectorBench& operator=(const DetectorBench&) = delete;

    void AddSurface(AnalyticSurfaceKind kind, const math::Affine3& shapeToWorld)
    {
        REQUIRE(SurfaceCount < Surfaces.GetSize());
        Surfaces[SurfaceCount] = {BENCH_FIRST_SURFACE_ID + SurfaceCount, kind, shapeToWorld};
        ++SurfaceCount;
    }
    void AddMask(const PlanarMask& mask, const math::Affine3& shapeToWorld)
    {
        AddSurface(AnalyticSurfaceKind::PlanarMask, shapeToWorld);
        Surfaces[SurfaceCount - 1].Mask = mask;
    }
    /// A quad centred at centerWorld with half extents along two axes.
    void AddQuad(math::Vector3 centerWorld, math::Vector3 halfXWorld, math::Vector3 halfYWorld)
    {
        REQUIRE(MeshCount < Meshes.GetSize());
        Quads[MeshCount] = Quad{{centerWorld - halfXWorld - halfYWorld,
                                 centerWorld + halfXWorld - halfYWorld,
                                 centerWorld + halfXWorld + halfYWorld,
                                 centerWorld - halfXWorld + halfYWorld}};
        Meshes[MeshCount].Geometry = {Quads[MeshCount].GetData(),
                                      Quads[MeshCount].GetSize(),
                                      QuadIndices.GetData(),
                                      QuadIndices.GetSize()};
        Items[MeshCount].SourceId = BENCH_FIRST_MESH_ID + MeshCount;
        Items[MeshCount].MeshIndex = static_cast<uint32>(MeshCount);
        ++MeshCount;
    }
    /// Refresh Inputs from the members, which it borrows.
    const SceneShaderInputs& MakeInputs()
    {
        Inputs = {};
        Inputs.Lights = {&Light, 1};
        Inputs.AnalyticSurfaces = {Surfaces.GetData(), SurfaceCount};
        Inputs.DetectorOrNull = &Detector;
        return Inputs;
    }
    [[nodiscard]] RenderGraphSceneDescription Describe()
    {
        RenderGraphSceneDescription description;
        description.Meshes = {Meshes.GetData(), MeshCount};
        description.Items = {Items.GetData(), MeshCount};
        description.Inputs = MakeInputs();
        description.HasMaterialInterface = true;
        return description;
    }
    [[nodiscard]] Array<VirtualDetectorCell> Measure()
    {
        Array<VirtualDetectorCell> cells;
        REQUIRE(cells.TryResize(usize{Detector.Columns} * Detector.Rows) == true);
        REQUIRE(MeasureVirtualDetector(Describe(), BENCH_SCENE_BYTES, {cells.GetData(), cells.GetSize()}) ==
                rhi::RasterStatus::Ready);
        return cells;
    }
};
/// Turn an axis-aligned bench into `frame`: half-planes, light and detector move together.
inline void MoveBench(DetectorBench& inoutBench, const BenchFrame& rigidFrame)
{
    const auto rotate = [&rigidFrame](math::Vector3 value) { return math::TransformVector(rigidFrame, value); };
    for (usize index = 0; index < inoutBench.SurfaceCount; ++index)
    {
        math::Affine3& shape = inoutBench.Surfaces[index].ShapeToWorld;
        shape.Translation = math::TransformPoint(rigidFrame, shape.Translation);
        for (math::Vector3& column : shape.Columns)
        {
            column = rotate(column);
        }
    }
    inoutBench.Light.Position = math::TransformPoint(rigidFrame, inoutBench.Light.Position);
    inoutBench.Light.Direction = rotate(inoutBench.Light.Direction);
    inoutBench.Detector.CenterWorld = math::TransformPoint(rigidFrame, inoutBench.Detector.CenterWorld);
    inoutBench.Detector.AxisXWorld = rotate(inoutBench.Detector.AxisXWorld);
    inoutBench.Detector.AxisYWorld = rotate(inoutBench.Detector.AxisYWorld);
}
/// A single slit 50 mm wide.
inline constexpr PlanarMask BENCH_SINGLE_SLIT =
{
    .OpeningCount = 1,
    .Openings = {{-0.025F, 0.025F}},
};
/// Two 40 mm openings whose centres lie 200 mm apart, with a 160 mm opaque strip between them.
inline constexpr PlanarMask BENCH_DOUBLE_SLIT =
{
    .OpeningCount = 2,
    .Openings = {{-0.12F, -0.08F}, {0.08F, 0.12F}},
};
/// A knife edge that is open over x < 0, as an analytic half-plane is.
inline constexpr PlanarMask BENCH_KNIFE_EDGE =
{
    .OpeningCount = 1,
    .Flags = content::scene_format::PLANAR_MASK_OPEN_BELOW,
    .Openings = {{0, 0}},
};
/// A rotation about a skewed axis with a translation: no world axis lies along the bench's edge.
inline BenchFrame MakeSkewedBenchFrame()
{
    // Rotation by 1.1 radians about (2, 3, 6) / 7.
    constexpr float32 AXIS_X = 2.0F / 7;
    constexpr float32 AXIS_Y = 3.0F / 7;
    constexpr float32 AXIS_Z = 6.0F / 7;
    constexpr float32 COSINE = 0.4535961214F;
    constexpr float32 SINE = 0.8912073601F;
    constexpr float32 REST = 1 - COSINE;
    return {{{COSINE + AXIS_X * AXIS_X * REST,
              AXIS_X * AXIS_Y * REST + AXIS_Z * SINE,
              AXIS_X * AXIS_Z * REST - AXIS_Y * SINE},
             {AXIS_X * AXIS_Y * REST - AXIS_Z * SINE,
              COSINE + AXIS_Y * AXIS_Y * REST,
              AXIS_Y * AXIS_Z * REST + AXIS_X * SINE},
             {AXIS_X * AXIS_Z * REST + AXIS_Y * SINE,
              AXIS_Y * AXIS_Z * REST - AXIS_X * SINE,
              COSINE + AXIS_Z * AXIS_Z * REST}},
            {0.4F, -0.7F, 1.3F}};
}
} // namespace ludus::graphics::renderer::testing
