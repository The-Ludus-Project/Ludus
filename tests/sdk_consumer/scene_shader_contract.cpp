#include "rg2_edge_hit.h"
#include "rg2_edge_visibility.h"
#include "rg2_line_visibility_loop.h"
#include "rg2_mixed_query_bvh.h"
#include "rg2_mixed_query_scan.h"
#include "rg2_planar_mask.h"
#include "rg2_salesin_jarosz_lines.h"
#include "rg2_scene_compute.h"
#include "rg2_scene_query_v2.h"
#include "rg2_scene_ray.h"
#include "rg2_scene_ray_package.h"
#include "rg2_single_slit_visibility.h"
#include "rg2_virtual_detector.h"

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/bounded_field.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/scene_query_layout.h>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>
#include <ludus/graphics/renderer/world_feature.hpp>
#include <ludus/graphics/rhi/render.h>

namespace renderer = ludus::graphics::renderer;

namespace
{
using namespace ludus::foundation;
namespace sceneRay = ludus::render_graph_packages::rg2_scene_ray;
namespace rhi = ludus::graphics::rhi;

template <typename Element>
bool AreValuesEqual(BorrowedView<const Element> first, BorrowedView<const Element> second) noexcept
{
    if (first.GetSize() != second.GetSize())
    {
        return false;
    }
    for (usize index = 0; index < first.GetSize(); ++index)
    {
        if (first[index] != second[index])
        {
            return false;
        }
    }
    return true;
}

// Compare the installed v1 cooker and reader without requiring hardware ray queries on this host.
bool CanRoundTripSceneRay(const renderer::RenderGraphPrograms& compiled) noexcept
{
    renderer::RenderGraphPackage package;
    if (package.Decode(RG2_SCENE_RAY_PACKAGE) != renderer::RenderGraphPackageStatus::Ready ||
        AreValuesEqual<uint8>(package.GetInterfaceIdentity(), sceneRay::INTERFACE_IDENTITY) == false)
    {
        return false;
    }
    const renderer::RenderGraphPrograms decoded = package.GetPrograms({}, {});
    const rhi::ShaderDescription& expected = compiled.RayCompute.Artifact;
    const rhi::ShaderDescription& actual = decoded.RayCompute.Artifact;
    return decoded.HasSceneShaderInterface == true && actual.Stage == rhi::ShaderStage::Compute &&
           renderer::RequiresHardwareRayTracing(package.GetPlan()) == true &&
           (actual.Spirv.IsEmpty() == false || actual.Msl.empty() == false) &&
           AreValuesEqual(actual.Spirv, expected.Spirv) == true && actual.SpirvEntry == expected.SpirvEntry &&
           actual.Msl == expected.Msl && actual.MslEntry == expected.MslEntry;
}

/// The same tracer cooked with an analytic provider beside either triangle provider, and one without it.
bool HaveAnalyticProviders(const renderer::RenderGraphPrograms& withoutProvider) noexcept
{
    const renderer::RenderGraphPrograms bvh = ludus::render_graph_packages::rg2_mixed_query_bvh::MakePrograms({}, {});
    const renderer::RenderGraphPrograms scan = ludus::render_graph_packages::rg2_mixed_query_scan::MakePrograms({}, {});
    const auto getSupport = [](const renderer::RenderGraphPrograms& programs) noexcept {
        return renderer::GetWorldFeatureSupport(programs, renderer::WorldFeature::AnalyticSurfaces);
    };
    return bvh.HasVoxelQueries == true && scan.HasVoxelQueries == false &&
           renderer::GetWorldFeatureSupport(bvh, renderer::WorldFeature::VoxelGrids) ==
               renderer::WorldFeatureSupport::Approximated &&
           bvh.HasFieldQueries == true && scan.HasFieldQueries == false &&
           renderer::GetWorldFeatureSupport(bvh, renderer::WorldFeature::DistanceFields) ==
               renderer::WorldFeatureSupport::Approximated &&
           renderer::GetWorldFeatureSupport(scan, renderer::WorldFeature::DistanceFields) ==
               renderer::WorldFeatureSupport::NotRendered &&
           bvh.HasAnalyticQueries == true && scan.HasAnalyticQueries == true &&
           bvh.RayCompute.Artifact.Stage == rhi::ShaderStage::Compute &&
           scan.RayCompute.Artifact.Stage == rhi::ShaderStage::Compute && withoutProvider.HasAnalyticQueries == false &&
           getSupport(bvh) == renderer::WorldFeatureSupport::Approximated &&
           getSupport(withoutProvider) == renderer::WorldFeatureSupport::NotRendered;
}

/// Measure one-quarter power on a half-plane's shadow boundary through the installed CPU reference, and find the
/// detector pass in the installed template's package.
bool CanMeasureVirtualDetector() noexcept
{
    constexpr uint32 COLUMNS = 3;
    constexpr usize SCENE_BYTES = usize{16} * 1024 * 1024;
    constexpr float64 QUARTER_TOLERANCE = 1e-6;
    renderer::AnalyticSurface edge;
    edge.SourceId = 1;
    edge.Kind = renderer::AnalyticSurfaceKind::HalfPlane;
    renderer::DirectLight light;
    light.SourceId = 2;
    light.Kind = renderer::LightKind::Directional;
    light.Intensity = 1;
    light.Direction = {0, 0, -1};
    renderer::VirtualDetector detector;
    detector.SourceId = 3;
    detector.CenterWorld = {0, 0, -1};
    detector.Columns = COLUMNS;
    detector.WavelengthWorld = 0.005F;
    renderer::RenderGraphSceneDescription scene;
    scene.Inputs.Lights = {&light, 1};
    scene.Inputs.AnalyticSurfaces = {&edge, 1};
    scene.Inputs.DetectorOrNull = &detector;
    scene.HasMaterialInterface = true;
    renderer::VirtualDetectorCell cells[COLUMNS];
    if (renderer::MeasureVirtualDetector(scene, SCENE_BYTES, {cells, COLUMNS}) != rhi::RasterStatus::Ready)
    {
        return false;
    }
    const float64 error = cells[1].RelativePower - 0.25;
    const renderer::RenderGraphPrograms programs =
        ludus::render_graph_packages::rg2_virtual_detector::MakePrograms({}, {});
    return cells[1].Status == renderer::VirtualDetectorStatus::Measured && error < QUARTER_TOLERANCE &&
           error > -QUARTER_TOLERANCE && cells[0].IsDirectVisible == true && cells[2].IsDirectVisible == false &&
           programs.HasAnalyticQueries == true && programs.HasPersistentRayBuffers == true &&
           programs.RayCompute.Artifact.Stage == rhi::ShaderStage::Compute;
}

/// Read a double slit's four edges and blocked centre through the installed CPU reference, and find the passes of a
/// graph that reads the same mask on the GPU without the detector's estimator.
bool CanReadPlanarMask() noexcept
{
    constexpr uint32 EDGE_COUNT = 4;
    constexpr float64 POSITION_TOLERANCE = 1e-6;
    constexpr float32 OUTER_WORLD = 0.12F;
    constexpr float32 INNER_WORLD = 0.08F;
    constexpr float64 POSITIONS[EDGE_COUNT]{-0.12, -0.08, 0.08, 0.12};
    constexpr float64 OPAQUE_SIDES[EDGE_COUNT]{-1, 1, -1, 1};
    renderer::AnalyticSurface surface;
    surface.SourceId = 1;
    surface.Kind = renderer::AnalyticSurfaceKind::PlanarMask;
    surface.Mask.OpeningCount = 2;
    surface.Mask.Openings[0] = {-OUTER_WORLD, -INNER_WORLD};
    surface.Mask.Openings[1] = {INNER_WORLD, OUTER_WORLD};
    if (renderer::GetAnalyticEdgeCount(surface) != EDGE_COUNT)
    {
        return false;
    }
    for (uint32 index = 0; index < EDGE_COUNT; ++index)
    {
        renderer::AnalyticEdge edge;
        if (renderer::TryGetAnalyticEdge({&surface, 1}, 0, index, edge) == false || edge.BoundaryId != index ||
            edge.OpaqueSideWorld.X != OPAQUE_SIDES[index] ||
            edge.PointWorld.X - POSITIONS[index] > POSITION_TOLERANCE ||
            edge.PointWorld.X - POSITIONS[index] < -POSITION_TOLERANCE)
        {
            return false;
        }
    }
    const renderer::RenderGraphPrograms programs = ludus::render_graph_packages::rg2_planar_mask::MakePrograms({}, {});
    // Down the middle, through the opaque strip.
    const renderer::AnalyticScreenSegment segment{{0, 0, 1}, {0, 0, -1}, 0, 2};
    return renderer::IsAnalyticScreenSegmentBlocked({&surface, 1}, segment, nullptr) == true &&
           programs.HasPlanarMaskQueries == true && programs.HasPersistentRayBuffers == true &&
           programs.RayCompute.Artifact.Stage == rhi::ShaderStage::Compute;
}

/// Select the nearer of a ball and an unbounded floor through the installed CPU intersection.
bool CanPickAnalyticSurfaces() noexcept
{
    constexpr uint64 BALL_SOURCE_ID = 7;
    constexpr uint64 FLOOR_SOURCE_ID = 8;
    constexpr float64 EYE_HEIGHT = 5;
    constexpr float64 BALL_DISTANCE = EYE_HEIGHT - 1;
    renderer::AnalyticSurface surfaces[2];
    surfaces[0].SourceId = FLOOR_SOURCE_ID;
    surfaces[0].Kind = renderer::AnalyticSurfaceKind::Plane;
    surfaces[1].SourceId = BALL_SOURCE_ID;
    surfaces[1].Kind = renderer::AnalyticSurfaceKind::Sphere;
    renderer::AnalyticSurfaceHit ball;
    renderer::AnalyticSurfaceHit floor;
    const math::Vector3d downWorld{0, 0, -1};
    return renderer::TryTraceAnalyticSurfaces(surfaces, {0, 0, EYE_HEIGHT}, downWorld, 0, 2 * EYE_HEIGHT, ball) ==
               true &&
           ball.SourceId == BALL_SOURCE_ID && ball.DistanceWorld == BALL_DISTANCE && ball.NormalWorld.Z == 1 &&
           renderer::TryTraceAnalyticSurfaces(surfaces, {2, 0, EYE_HEIGHT}, downWorld, 0, 2 * EYE_HEIGHT, floor) ==
               true &&
           floor.SourceId == FLOOR_SOURCE_ID && floor.DistanceWorld == EYE_HEIGHT && floor.IsFrontFace == true;
}

/// March a unit ball through the installed CPU provider, then with a budget too small for the same ray.
bool CanMarchBoundedFields() noexcept
{
    constexpr uint64 BALL_SOURCE_ID = 9;
    constexpr float64 EYE_HEIGHT = 5;
    constexpr float64 OFFSET = 0.5;
    constexpr float64 DISTANCE_TOLERANCE = 1e-4;
    renderer::BoundedField ball;
    ball.SourceId = BALL_SOURCE_ID;
    ball.HalfExtent = {0, 0, 0};
    ball.Radius = 1;
    const renderer::BoundedFieldRay rayWorld{{OFFSET, 0, EYE_HEIGHT}, {0, 0, -1}, 0, 2 * EYE_HEIGHT};
    const float64 expected = EYE_HEIGHT - math::Sqrt(1 - OFFSET * OFFSET);
    renderer::BoundedFieldHit hit;
    if (renderer::TraceBoundedFields({&ball, 1}, rayWorld, hit) != renderer::BoundedFieldStatus::Hit ||
        hit.SourceId != BALL_SOURCE_ID || math::Abs(hit.DistanceWorld - expected) > DISTANCE_TOLERANCE ||
        math::Abs(hit.NormalWorld.X - OFFSET) > DISTANCE_TOLERANCE ||
        renderer::TestBoundedFieldVisibility({&ball, 1}, rayWorld) != renderer::BoundedFieldStatus::Hit)
    {
        return false;
    }
    ball.MaximumSteps = 1;
    return renderer::TraceBoundedFields({&ball, 1}, rayWorld, hit) == renderer::BoundedFieldStatus::StepBudget &&
           hit.SourceId == BALL_SOURCE_ID && hit.DistanceWorld < expected &&
           renderer::TestBoundedFieldVisibility({&ball, 1}, rayWorld) == renderer::BoundedFieldStatus::StepBudget;
}
} // namespace

int main()
{
    // Compile/link through installed exports and verify the generated runtime profile.
    const renderer::RenderGraphPrograms programs = ludus::render_graph_packages::rg2_scene_ray::MakePrograms({}, {});
    if (CanRoundTripSceneRay(programs) == false)
    {
        return 1;
    }
    // A scene compute pass cooks into the same native ray kernel, always with the persistent wrapper.
    const renderer::RenderGraphPrograms compute = ludus::render_graph_packages::rg2_scene_compute::MakePrograms({}, {});
    // A triangle-loop kernel calling the line visibility query cooks against the installed scene helper.
    const renderer::RenderGraphPrograms lines =
        ludus::render_graph_packages::rg2_line_visibility_loop::MakePrograms({}, {});
    // The installed point-and-line MIS template: a primary pass and three shade passes, all on the
    // triangle loop, so the package needs no native ray profile.
    const renderer::RenderGraphPrograms pointLine =
        ludus::render_graph_packages::rg2_salesin_jarosz_lines::MakePrograms({}, {});
    // Scene query interface v2 (scene_query.slang) through the installed helper: a buffer-only compute pass.
    const renderer::RenderGraphPrograms sceneQuery =
        ludus::render_graph_packages::rg2_scene_query_v2::MakePrograms({}, {});
    const bool isSceneQueryValid = sceneQuery.HasSceneShaderInterface == true &&
                                   sceneQuery.HasPersistentRayBuffers == true &&
                                   sceneQuery.RayCompute.Artifact.Stage == ludus::graphics::rhi::ShaderStage::Compute;
    // Checked diffraction edges (scene_edge_hit.slang) through the installed helper: a buffer-only compute pass.
    const renderer::RenderGraphPrograms edgeHit = ludus::render_graph_packages::rg2_edge_hit::MakePrograms({}, {});
    const bool isEdgeHitValid = edgeHit.HasSceneShaderInterface == true && edgeHit.HasPersistentRayBuffers == true &&
                                edgeHit.RayCompute.Artifact.Stage == ludus::graphics::rhi::ShaderStage::Compute;
    // Edge visibility (scene_edge_visibility.slang) through the installed helper: a Slang and a LUSL compute pass.
    const renderer::RenderGraphPrograms edgeVisibility =
        ludus::render_graph_packages::rg2_edge_visibility::MakePrograms({}, {});
    const bool isEdgeVisibilityValid =
        edgeVisibility.HasSceneShaderInterface == true && edgeVisibility.HasPersistentRayBuffers == true &&
        edgeVisibility.RayCompute.Artifact.Stage == ludus::graphics::rhi::ShaderStage::Compute;
    // Single-slit visibility fix and both UTD legs (issue 3943) through the installed helper and luslc quick fix.
    const renderer::RenderGraphPrograms singleSlit =
        ludus::render_graph_packages::rg2_single_slit_visibility::MakePrograms({}, {});
    const bool isSingleSlitValid = singleSlit.HasSceneShaderInterface == true &&
                                   singleSlit.HasPersistentRayBuffers == true &&
                                   singleSlit.RayCompute.Artifact.Stage == ludus::graphics::rhi::ShaderStage::Compute;
    const renderer::RenderGraphPlan pointLinePlan = ludus::render_graph_packages::rg2_salesin_jarosz_lines::MakePlan();
    constexpr ludus::foundation::usize POINT_LINE_PASS_COUNT = 4;
    const bool isPointLineValid =
        pointLine.HasSceneShaderInterface == true && pointLine.HasPersistentRayBuffers == true &&
        pointLine.RayCompute.Artifact.Stage == ludus::graphics::rhi::ShaderStage::Compute &&
        pointLinePlan.Passes.GetSize() == POINT_LINE_PASS_COUNT && renderer::UsesRayTracing(pointLinePlan) == true &&
        renderer::RequiresHardwareRayTracing(pointLinePlan) == false;
    static_assert(renderer::SCENE_LINE_INTERVAL_CAPACITY == LUDUS_SCENE_LINE_INTERVAL_CAPACITY);
    // The installed v2 hit record layout: three uint4 words.
    constexpr ludus::foundation::uint32 HIT_RECORD_WORD_BYTES = 16;
    static_assert(LUDUS_SCENE_HIT_RECORD_BYTES == LUDUS_SCENE_HIT_RECORD_WORDS * HIT_RECORD_WORD_BYTES);
    static_assert(renderer::SCENE_LINE_INTERVAL_MERGE_TOLERANCE > 0 &&
                  renderer::SCENE_LINE_INTERVAL_MERGE_TOLERANCE < 1);
    return programs.HasSceneShaderInterface == true && lines.HasSceneShaderInterface == true &&
                   lines.HasPersistentRayBuffers == true &&
                   lines.RayCompute.Artifact.Stage == ludus::graphics::rhi::ShaderStage::Compute &&
                   programs.RayCompute.Artifact.Stage == ludus::graphics::rhi::ShaderStage::Compute &&
                   compute.HasSceneShaderInterface == true && compute.HasPersistentRayBuffers == true &&
                   compute.RayCompute.Artifact.Stage == ludus::graphics::rhi::ShaderStage::Compute &&
                   isPointLineValid == true && isSceneQueryValid == true && isEdgeHitValid == true &&
                   HaveAnalyticProviders(sceneQuery) == true && CanPickAnalyticSurfaces() == true &&
                   CanMarchBoundedFields() == true && CanMeasureVirtualDetector() == true &&
                   CanReadPlanarMask() == true && isEdgeVisibilityValid == true && isSingleSlitValid == true
               ? 0
               : 1;
}
