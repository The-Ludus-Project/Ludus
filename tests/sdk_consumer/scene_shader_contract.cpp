#include "rg2_edge_hit.h"
#include "rg2_edge_visibility.h"
#include "rg2_line_visibility_loop.h"
#include "rg2_salesin_jarosz_lines.h"
#include "rg2_scene_compute.h"
#include "rg2_scene_query_v2.h"
#include "rg2_scene_ray.h"
#include "rg2_scene_ray_package.h"

#include <ludus/foundation/base/borrowed_view.hpp>

#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/scene_query_layout.h>
#include <ludus/graphics/renderer/scene_shader.hpp>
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
                   isEdgeVisibilityValid == true
               ? 0
               : 1;
}
