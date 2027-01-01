#include "../src/internal/mesh_changes.h"
#include "../src/internal/render_graph_storage.h"
#include "../src/internal/render_graph_upscale.h"
#include "../src/internal/terrain_normals.h"
#include "internal/lifecycle.h"
#include "reference_raster.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_capture.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstring>
#include <limits>
#include <string_view>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace format = ludus::content::render_graph_format;
namespace ludus::graphics::rhi::backend
{
extern uint32 PendingToken;
extern StartupError ImmediateError;
extern FrameStatus NextFrame;
extern Backend ActiveKind;
extern bool IsSelectionSupported;
} // namespace ludus::graphics::rhi::backend
namespace
{
constexpr usize INPUT_COUNT = 6;
constexpr usize COMPOSITE_INPUT_COUNT = 1;
constexpr usize COMPOSITE_BINDING_COUNT = 2;
constexpr usize RESOURCE_COUNT = 2;
constexpr usize PASS_COUNT = 1;
constexpr usize VERTEX_COUNT = 3;
constexpr usize TEXEL_BYTES = 4;
constexpr usize INDEX_COUNT = 3;
constexpr usize MESH_COUNT = 1;
constexpr usize ITEM_COUNT = 1;
constexpr usize CAMERA_COUNT = 1;
constexpr usize UNIFORM_VALUE_COUNT = 4;
constexpr usize UNIFORM_BLOCK_COUNT = 2;
constexpr usize UNIFORM_FIELD_COUNT = 4;
constexpr usize WGSL_MATERIAL_BYTES = 16;
constexpr usize METAL_MATERIAL_BYTES = 32;
struct GraphFixture final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    renderer::RenderGraph Graph;
    StaticArray<format::Resource, RESOURCE_COUNT> Resources{
        {{96, 64, format::Aspect::Color, 0, 0, 1}, {96, 64, format::Aspect::Depth, 0, 0, 0}}};
    StaticArray<format::Pass, PASS_COUNT> Passes{{{format::Technique::ColorAndDepth,
                                                   0,
                                                   0,
                                                   1,
                                                   format::Load::Clear,
                                                   format::Store::Store,
                                                   format::Load::Clear,
                                                   format::Store::Store,
                                                   0}}};
    StaticArray<format::Camera, CAMERA_COUNT> Targets{{{0}}};
    /// Material {Float3 tint; Float32 gain} read by the opaque color fragment at slot 0.
    StaticArray<format::UniformBinding, 1> UniformBindings{
        {{format::Technique::ColorAndDepth, 0, format::Visibility::Fragment, 0, UNIFORM_VALUE_COUNT}}};
    StaticArray<format::UniformBlock, UNIFORM_BLOCK_COUNT> UniformBlocks{
        {{0, format::ShaderTarget::Wgsl, WGSL_MATERIAL_BYTES}, {0, format::ShaderTarget::Metal, METAL_MATERIAL_BYTES}}};
    StaticArray<format::UniformField, UNIFORM_FIELD_COUNT> UniformFields{{{0, format::ShaderTarget::Wgsl, 0, 3, 0},
                                                                          {0, format::ShaderTarget::Wgsl, 3, 1, 12},
                                                                          {0, format::ShaderTarget::Metal, 0, 3, 0},
                                                                          {0, format::ShaderTarget::Metal, 3, 1, 16}}};
    StaticArray<rhi::RasterBinding, 1> MaterialBindings{
        {{0, rhi::RasterBindingKind::UniformBuffer, rhi::RasterVisibility::Fragment, METAL_MATERIAL_BYTES}}};
    bool IsBound = false;
    StaticArray<rhi::RasterShaderInput, INPUT_COUNT> Inputs{};
    StaticArray<rhi::RasterShaderInput, COMPOSITE_INPUT_COUNT> CompositeInputs{{{0, rhi::RasterVertexFormat::Float4}}};
    StaticArray<rhi::RasterBinding, COMPOSITE_BINDING_COUNT> CompositeBindings{
        {{0, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
         {1, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0}}};
    StaticArray<math::Vector3, VERTEX_COUNT> Positions{{{-.1F, -.1F, .5F}, {.1F, -.1F, .5F}, {0, .1F, .5F}}};
    StaticArray<uint32, INDEX_COUNT> Indices{{0, 1, 2}};
    StaticArray<renderer::RenderGraphMesh, MESH_COUNT> Meshes{};
    StaticArray<renderer::RenderGraphItem, ITEM_COUNT> Items{};
    StaticArray<renderer::ViewDescription, CAMERA_COUNT> Cameras{};
    explicit GraphFixture(bool hasRasterProfile = true)
    {
        rhi::Shutdown();
        rhi::reference::Reset();
        rhi::reference::ProfileAvailable = hasRasterProfile;
        rhi::backend::ImmediateError = rhi::StartupError::None;
        rhi::backend::NextFrame = rhi::FrameStatus::Ready;
        rhi::backend::ActiveKind = rhi::Backend::WebGPU;
        rhi::backend::IsSelectionSupported = true;
        REQUIRE(rhi::CreateDevice({}, {}, {}, Device, Surface) == rhi::DeviceStatus::Pending);
        rhi::internal::Complete(rhi::backend::PendingToken, rhi::StartupError::None, {4096, 16384});
        for (uint32 i = 0; i < INPUT_COUNT; ++i)
        {
            Inputs[i] = {i, i == 0 ? rhi::RasterVertexFormat::Float3 : rhi::RasterVertexFormat::Float4};
        }
        Meshes[0].Geometry.Positions = Positions.GetData();
        Meshes[0].Geometry.VertexCount = Positions.GetSize();
        Meshes[0].Geometry.Indices = Indices.GetData();
        Meshes[0].Geometry.IndexCount = Indices.GetSize();
        Items[0].SourceId = 42;
        Items[0].Material.Color = {1, 1, 1, 1};
    }
    ~GraphFixture()
    {
        Graph.Reset();
        rhi::Shutdown();
    }
    [[nodiscard]] LUDUS_INLINE renderer::RenderGraphPlan MakePlan() const noexcept
    {
        if (IsBound == false)
        {
            return {{format::VERSION, RESOURCE_COUNT, PASS_COUNT, CAMERA_COUNT, 0, 0, 0, 0},
                    {Resources.GetData(), Resources.GetSize()},
                    {Targets.GetData(), Targets.GetSize()},
                    {Passes.GetData(), Passes.GetSize()},
                    {},
                    {},
                    {}};
        }
        return {{format::VERSION,
                 RESOURCE_COUNT,
                 PASS_COUNT,
                 CAMERA_COUNT,
                 UNIFORM_VALUE_COUNT,
                 1,
                 UNIFORM_BLOCK_COUNT,
                 UNIFORM_FIELD_COUNT},
                {Resources.GetData(), Resources.GetSize()},
                {Targets.GetData(), Targets.GetSize()},
                {Passes.GetData(), Passes.GetSize()},
                {UniformBindings.GetData(), UniformBindings.GetSize()},
                {UniformBlocks.GetData(), UniformBlocks.GetSize()},
                {UniformFields.GetData(), UniformFields.GetSize()}};
    }
    [[nodiscard]] renderer::RenderGraphPrograms MakePrograms() const
    {
        renderer::RenderGraphPrograms programs;
        programs.ColorVertex.Artifact.Stage = rhi::ShaderStage::Vertex;
        programs.ColorVertex.Artifact.Wgsl = "flat vertex fixture";
        programs.ColorVertex.Artifact.WgslEntry = "VertexMain";
        programs.ColorVertex.Inputs = {Inputs.GetData(), Inputs.GetSize()};
        programs.ColorFragment.Artifact.Stage = rhi::ShaderStage::Fragment;
        programs.ColorFragment.Artifact.Wgsl = "flat fragment fixture";
        programs.ColorFragment.Artifact.WgslEntry = "FragmentMain";
        programs.DepthVertex = programs.ColorVertex;
        programs.DepthFragment = programs.ColorFragment;
        // The masked family has its own authored stages; its depth entry is a distinct coverage function.
        programs.MaskedColorVertex = programs.ColorVertex;
        programs.MaskedColorFragment = programs.ColorFragment;
        programs.MaskedColorFragment.Artifact.Wgsl = "masked color fixture";
        programs.MaskedDepthVertex = programs.ColorVertex;
        programs.MaskedDepthFragment = programs.ColorFragment;
        programs.MaskedDepthFragment.Artifact.Wgsl = "masked coverage fixture";
        if (IsBound == true)
        {
            programs.ColorFragment.Bindings = {MaterialBindings.GetData(), MaterialBindings.GetSize()};
        }
        programs.CompositeVertex.Artifact.Stage = rhi::ShaderStage::Vertex;
        programs.CompositeVertex.Artifact.Wgsl = "composite vertex fixture";
        programs.CompositeVertex.Artifact.WgslEntry = "VertexMain";
        programs.CompositeVertex.Inputs = {CompositeInputs.GetData(), CompositeInputs.GetSize()};
        programs.CompositeFragment.Artifact.Stage = rhi::ShaderStage::Fragment;
        programs.CompositeFragment.Artifact.Wgsl = "composite fragment fixture";
        programs.CompositeFragment.Artifact.WgslEntry = "FragmentMain";
        programs.CompositeFragment.Bindings = {CompositeBindings.GetData(), CompositeBindings.GetSize()};
        return programs;
    }
    rhi::RasterStatus Initialize()
    {
        return Graph.Initialize(Device, MakePlan(), MakePrograms());
    }
    rhi::RasterStatus
    Update(renderer::RenderGraphReport& outReport,
           renderer::RenderGraphCoveragePolicy policy = renderer::RenderGraphCoveragePolicy::RejectIncomplete,
           uint64 revision = 1)
    {
        return Graph.Update({Meshes.GetData(), Meshes.GetSize()},
                            {Items.GetData(), Items.GetSize()},
                            {Cameras.GetData(), Cameras.GetSize()},
                            revision,
                            policy,
                            outReport);
    }
};
} // namespace
TEST_CASE("RG2 renders a retained extraction without creating shaders or pipelines during draw", "[render-graph]")
{
    GraphFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    CHECK(report.Covered == 2);
    CHECK(report.IsReady == true);
    const usize shaderCreates = rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)];
    const usize pipelineCreates = rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Pipeline)];
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(completion.IsNull() == false);
    CHECK(rhi::reference::Draws == 1);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)] == shaderCreates);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Pipeline)] == pipelineCreates);
    rhi::TextureHandle output;
    rhi::TextureAspect aspect;
    CHECK(fixture.Graph.GetExport(0, output, aspect) == rhi::RasterStatus::NotReady);
    rhi::reference::Completed = rhi::reference::Submitted;
    REQUIRE(fixture.Graph.GetExport(0, output, aspect) == rhi::RasterStatus::Ready);
    CHECK(aspect == rhi::TextureAspect::Color);
}
TEST_CASE("RG2 raster graphs keep finite reverse-Z cameras and reject infinite ones", "[render-graph]")
{
    GraphFixture fixture;
    CHECK(fixture.Graph.CanUseReverseDepth() == false);
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.CanUseReverseDepth() == true);
    renderer::ProjectionDescription projection;
    projection.Kind = renderer::ProjectionKind::Perspective;
    projection.Near = .01F;
    projection.Far = 10;
    renderer::ViewMapping mapping;
    REQUIRE(renderer::ResolveViewMapping({96, 64, renderer::ScreenFit::Stretch}, {0, 0, 96, 64}, 96, 64, mapping) ==
            rhi::RasterStatus::Ready);
    REQUIRE(renderer::BuildViewDescription(projection, mapping, fixture.Cameras[0]) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Cameras[0].Depth == renderer::DepthConvention::ReverseZ);
    // The camera looks down -Z from the origin; place the fixture triangle in front of it.
    fixture.Items[0].MeshToWorld.Translation.Z = -1;
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::reference::Draws == 1);
    CHECK(rhi::reference::Pass.Description.ClearDepth == 0);
    CHECK(rhi::reference::Pipelines[rhi::reference::Packet.Pipeline].DepthCompare == rhi::RasterDepthCompare::Greater);

    // The conventional rewrite would need a far plane, and graph overlays bound a finite frustum.
    projection.Kind = renderer::ProjectionKind::PerspectiveInfinite;
    REQUIRE(renderer::BuildViewDescription(projection, mapping, fixture.Cameras[0]) == rhi::RasterStatus::Ready);
    CHECK(fixture.Update(report, renderer::RenderGraphCoveragePolicy::RejectIncomplete, 2) ==
          rhi::RasterStatus::Unsupported);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 1);
}
TEST_CASE("RG2 diagnostic allocation access admits transient depth after producer completion", "[render-graph]")
{
    GraphFixture fixture;
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect = rhi::TextureAspect::Color;
    CHECK(fixture.Graph.GetResourceAllocation(0, texture, aspect) == rhi::RasterStatus::InvalidDescription);
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetResourceAllocation(RESOURCE_COUNT, texture, aspect) ==
          rhi::RasterStatus::InvalidDescription);
    // No completed frame yet: nothing to inspect.
    CHECK(fixture.Graph.GetResourceAllocation(1, texture, aspect) == rhi::RasterStatus::NotReady);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetResourceAllocation(1, texture, aspect) == rhi::RasterStatus::NotReady);
    rhi::reference::Completed = rhi::reference::Submitted;
    // The unexported depth resource is GetExport-invisible but inspectable, on its backing's allocation.
    CHECK(fixture.Graph.GetExport(1, texture, aspect) == rhi::RasterStatus::InvalidDescription);
    rhi::TextureHandle exported;
    REQUIRE(fixture.Graph.GetExport(0, exported, aspect) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Graph.GetResourceAllocation(1, texture, aspect) == rhi::RasterStatus::Ready);
    CHECK(aspect == rhi::TextureAspect::Depth);
    REQUIRE(fixture.Graph.GetResourceAllocation(0, texture, aspect) == rhi::RasterStatus::Ready);
    CHECK(aspect == rhi::TextureAspect::Color);
}
TEST_CASE("RG2 unsupported material coverage retains the previous drawable scene", "[render-graph]")
{
    GraphFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    fixture.Items[0].Coverage = renderer::RenderGraphMaterial::Masked;
    CHECK(fixture.Update(report, renderer::RenderGraphCoveragePolicy::RejectIncomplete, 2) ==
          rhi::RasterStatus::Unsupported);
    CHECK(report.Unsupported == 2);
    CHECK(report.IsAccepted == false);
    CHECK(fixture.Graph.GetCoverage()[0].Reason == renderer::RenderGraphReason::Material);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Draws == 1);
}
TEST_CASE("RG2 diagnostic color renders without claiming required depth coverage", "[render-graph]")
{
    GraphFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    fixture.Items[0].Coverage = renderer::RenderGraphMaterial::Unsupported;
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report, renderer::RenderGraphCoveragePolicy::DiagnosticColor) == rhi::RasterStatus::Ready);
    CHECK(report.Covered == 0);
    CHECK(report.Unsupported == 2);
    const BorrowedView<const renderer::RenderGraphCoverageRecord> records = fixture.Graph.GetCoverage();
    CHECK(records[0].HasDiagnosticRoute == true);
    CHECK(records[1].HasDiagnosticRoute == false);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Draws == 1);
}
TEST_CASE("RG2 authored exclusion is different from unsupported or culled geometry", "[render-graph]")
{
    GraphFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    fixture.Items[0].IsIntentionallyExcluded = true;
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    CHECK(report.Excluded == 2);
    CHECK(report.Covered == 0);
    CHECK(report.Unsupported == 0);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Draws == 0);
}
TEST_CASE("RG2 rejects undefined exported depth and malformed numeric plans before GPU setup", "[render-graph]")
{
    GraphFixture fixture;
    fixture.Resources[1].IsExported = 1;
    fixture.Targets[0].Target = 1;
    fixture.Passes[0].DepthStore = format::Store::Discard;
    CHECK(fixture.Initialize() == rhi::RasterStatus::InvalidDescription);
    fixture.Passes[0].DepthStore = format::Store::Store;
    fixture.Resources[1].Backing = 31;
    CHECK(fixture.Initialize() == rhi::RasterStatus::InvalidDescription);
}
TEST_CASE("RG2 pending and failed replacements retain the last drawable extraction", "[render-graph]")
{
    GraphFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    rhi::reference::Next = rhi::RasterStatus::Pending;
    fixture.Items[0].MeshToWorld.Translation.X = 100;
    REQUIRE(fixture.Update(report, renderer::RenderGraphCoveragePolicy::RejectIncomplete, 2) ==
            rhi::RasterStatus::Pending);
    CHECK(report.IsAccepted == true);
    CHECK(report.IsReady == false);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Draws == 1);
    for (usize i = 0; i < rhi::reference::PendingCount; ++i)
    {
        rhi::internal::RasterComplete(rhi::reference::PendingRequests[i], rhi::RasterStatus::Failed);
    }
    rhi::reference::Next = rhi::RasterStatus::Ready;
    CHECK(fixture.Graph.Poll() == rhi::RasterStatus::Failed);
    rhi::reference::Completed = rhi::reference::Submitted;
    completion = {};
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Draws == 2);
}
TEST_CASE("RG2 camera edits and streaming source changes publish only after readiness", "[render-graph]")
{
    GraphFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    rhi::reference::Next = rhi::RasterStatus::Pending;
    fixture.Items[0].MeshToWorld.Translation.X = 100;
    REQUIRE(fixture.Update(report, renderer::RenderGraphCoveragePolicy::RejectIncomplete, 2) ==
            rhi::RasterStatus::Pending);
    for (usize i = 0; i < rhi::reference::PendingCount; ++i)
    {
        rhi::internal::RasterComplete(rhi::reference::PendingRequests[i], rhi::RasterStatus::Ready);
    }
    rhi::reference::Next = rhi::RasterStatus::Ready;
    REQUIRE(fixture.Graph.Poll() == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Draws == 0);
    fixture.Items[0].MeshToWorld.Translation.X = 0;
    REQUIRE(fixture.Update(report, renderer::RenderGraphCoveragePolicy::RejectIncomplete, 3) ==
            rhi::RasterStatus::Ready);
    rhi::reference::Completed = rhi::reference::Submitted;
    completion = {};
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Draws == 1);
}
TEST_CASE("RG2 unmatched layouts can use explicit bounds proxies without reading unknown vertex data", "[render-graph]")
{
    GraphFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    fixture.Meshes[0].Layout = renderer::RenderGraphLayout::Unsupported;
    fixture.Meshes[0].Geometry = {};
    fixture.Meshes[0].HasDiagnosticBounds = true;
    fixture.Meshes[0].BoundsMesh = {{-.1F, -.1F, .4F}, {.1F, .1F, .6F}};
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report, renderer::RenderGraphCoveragePolicy::DiagnosticColor) == rhi::RasterStatus::Ready);
    CHECK(report.Unsupported == 2);
    CHECK(fixture.Graph.GetCoverage()[0].Reason == renderer::RenderGraphReason::Layout);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Draws == 1);
}
TEST_CASE("RG2 duplicate draw-item identities are conflicting even under diagnostic policy", "[render-graph]")
{
    GraphFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    constexpr usize DUPLICATE_COUNT = 2;
    StaticArray<renderer::RenderGraphItem, DUPLICATE_COUNT> items{{fixture.Items[0], fixture.Items[0]}};
    renderer::RenderGraphReport report;
    CHECK(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                               {items.GetData(), items.GetSize()},
                               {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                               1,
                               renderer::RenderGraphCoveragePolicy::DiagnosticColor,
                               report) == rhi::RasterStatus::Unsupported);
    CHECK(report.Conflicting == 4);
    CHECK(report.IsAccepted == false);
}
TEST_CASE("RG2 standalone depth output is authored, initialized and completion gated", "[render-graph]")
{
    GraphFixture fixture;
    fixture.Resources[0].IsExported = 0;
    fixture.Resources[1].IsExported = 1;
    fixture.Targets[0].Target = 1;
    fixture.Passes[0].Program = format::Technique::DepthOnly;
    fixture.Passes[0].Color = format::ABSENT;
    fixture.Passes[0].ColorLoad = format::Load::Discard;
    fixture.Passes[0].ColorStore = format::Store::Discard;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    CHECK(report.Covered == 1);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    rhi::reference::Completed = rhi::reference::Submitted;
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    REQUIRE(fixture.Graph.GetExport(1, texture, aspect) == rhi::RasterStatus::Ready);
    CHECK(aspect == rhi::TextureAspect::Depth);
    rhi::RasterTextureState textureState;
    REQUIRE(rhi::GetTextureState(fixture.Device, texture, textureState) == rhi::RasterStatus::Ready);
    CHECK(textureState.DepthDefined == true);
}
TEST_CASE("RG2 rejects active cameras with no route, independent depth backing and unsupported interfaces",
          "[render-graph]")
{
    GraphFixture fixture;
    renderer::RenderGraphPlan plan = fixture.MakePlan();
    plan.Description.CameraCount = 2;
    CHECK(fixture.Graph.Initialize(fixture.Device, plan, fixture.MakePrograms()) ==
          rhi::RasterStatus::InvalidDescription);
    fixture.Resources[1].Backing = 1;
    CHECK(fixture.Initialize() == rhi::RasterStatus::Unsupported);
    fixture.Resources[1].Backing = 0;
    renderer::RenderGraphPrograms programs = fixture.MakePrograms();
    programs.ColorVertex.Inputs = {};
    CHECK(fixture.Graph.Initialize(fixture.Device, fixture.MakePlan(), programs) == rhi::RasterStatus::Unsupported);
}
TEST_CASE("RG2 a rejected newer report stays distinct from an older pending publication", "[render-graph]")
{
    GraphFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 1);
    rhi::reference::Next = rhi::RasterStatus::Pending;
    REQUIRE(fixture.Update(report, renderer::RenderGraphCoveragePolicy::RejectIncomplete, 2) ==
            rhi::RasterStatus::Pending);
    fixture.Items[0].Coverage = renderer::RenderGraphMaterial::Masked;
    REQUIRE(fixture.Update(report, renderer::RenderGraphCoveragePolicy::RejectIncomplete, 3) ==
            rhi::RasterStatus::Unsupported);
    for (usize i = 0; i < rhi::reference::PendingCount; ++i)
    {
        rhi::internal::RasterComplete(rhi::reference::PendingRequests[i], rhi::RasterStatus::Ready);
    }
    rhi::reference::Next = rhi::RasterStatus::Ready;
    REQUIRE(fixture.Graph.Poll() == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 2);
    CHECK(fixture.Graph.GetReport().SceneRevision == 3);
    CHECK(fixture.Graph.GetReport().IsAccepted == false);
    CHECK(fixture.Graph.GetReport().IsReady == false);
}
TEST_CASE("RG2 resize preflight rejects before frame acquisition and keeps the drawable revision", "[render-graph]")
{
    GraphFixture fixture;
    fixture.Resources[0].IsSurface = 1;
    fixture.Resources[0].IsExported = 0;
    fixture.Resources[1].IsSurface = 1;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    CHECK(fixture.Graph.Render(fixture.Surface, 192, 128, completion) == rhi::RasterStatus::NotReady);
    CHECK(completion.IsNull() == true);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 1);
    rhi::DeviceInfo information;
    REQUIRE(rhi::GetDeviceInfo(fixture.Device, information) == rhi::DeviceStatus::Ready);
    CHECK(information.FrameOpen == false);
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Draws == 1);
}
TEST_CASE("RG2 culling never hides incompatible streamed material slots", "[render-graph]")
{
    GraphFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    constexpr usize MIXED_ITEM_COUNT = 2;
    StaticArray<renderer::RenderGraphItem, MIXED_ITEM_COUNT> items{{fixture.Items[0], fixture.Items[0]}};
    items[1].SourceId = 43;
    items[1].Coverage = renderer::RenderGraphMaterial::Transparent;
    items[1].MeshToWorld.Translation.X = 100;
    renderer::RenderGraphReport report;
    CHECK(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                               {items.GetData(), items.GetSize()},
                               {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                               1,
                               renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                               report) == rhi::RasterStatus::Unsupported);
    CHECK(report.Covered == 2);
    CHECK(report.Unsupported == 2);
    CHECK(fixture.Graph.GetCoverage().GetSize() == 4);
    CHECK(report.UnsupportedTransparent == 1);
    CHECK(report.TransparentSourceId == items[1].SourceId);
    CHECK(report.TransparentCamera == 0);
}
TEST_CASE("RG2 rejects invalid draw selection before pipeline setup", "[render-graph][draw-selection]")
{
    GraphFixture fixture;
    fixture.Passes[0].Selection = format::DrawSelection::Masked;
    CHECK(fixture.Initialize() == rhi::RasterStatus::InvalidDescription);
    fixture.Passes[0].Selection = format::DrawSelection::Transparent;
    CHECK(fixture.Initialize() == rhi::RasterStatus::InvalidDescription);
    fixture.Passes[0].Selection = static_cast<format::DrawSelection>(format::ABSENT);
    CHECK(fixture.Initialize() == rhi::RasterStatus::InvalidDescription);
    fixture.Passes[0].Selection = format::DrawSelection::Opaque;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
}
TEST_CASE("RG2 blended coverage is disjoint and tests the opaque depth without writing it",
          "[render-graph][draw-selection]")
{
    GraphFixture fixture;
    constexpr usize MIXED_COUNT = 2;
    StaticArray<format::Pass, MIXED_COUNT> passes{{fixture.Passes[0], fixture.Passes[0]}};
    passes[1].Program = static_cast<format::Technique>(format::LEGACY_TECHNIQUE_COUNT);
    passes[1].Selection = format::DrawSelection::Transparent;
    passes[1].DepthLoad = format::Load::Load;
    passes[1].ColorLoad = format::Load::Load;
    renderer::RenderGraphPlan plan = fixture.MakePlan();
    plan.Description.PassCount = MIXED_COUNT;
    plan.Passes = {passes.GetData(), passes.GetSize()};
    renderer::RenderGraphPrograms programs = fixture.MakePrograms();
    programs.AdditionalRasterStages[0] = programs.ColorVertex;
    programs.AdditionalRasterStages[1] = programs.ColorFragment;
    REQUIRE(fixture.Graph.Initialize(fixture.Device, plan, programs) == rhi::RasterStatus::Ready);
    StaticArray<renderer::RenderGraphItem, MIXED_COUNT> items{{fixture.Items[0], fixture.Items[0]}};
    items[1].SourceId = 43;
    items[1].Coverage = renderer::RenderGraphMaterial::Transparent;
    items[1].Material.Color.W = .5F;
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                 {items.GetData(), items.GetSize()},
                                 {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                 1,
                                 renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                 report) == rhi::RasterStatus::Ready);
    CHECK(report.Covered == 4);
    CHECK(report.Conflicting == 0);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Draws == MIXED_COUNT);
    const rhi::internal::RasterPipelineInfo& pipeline = rhi::reference::Pipelines[rhi::reference::Packet.Pipeline];
    CHECK(pipeline.Blend == true);
    CHECK(pipeline.DepthWrite == false);
    CHECK(pipeline.DepthCompare == rhi::RasterDepthCompare::Less);
}

TEST_CASE("RG2 required camera target cannot be replaced by an unrelated export", "[render-graph]")
{
    GraphFixture fixture;
    fixture.Resources[1].IsExported = 1;
    fixture.Targets[0].Target = 0;
    fixture.Passes[0].Program = format::Technique::DepthOnly;
    fixture.Passes[0].Color = format::ABSENT;
    fixture.Passes[0].ColorLoad = format::Load::Discard;
    fixture.Passes[0].ColorStore = format::Store::Discard;
    fixture.Resources[0].IsExported = 0;
    CHECK(fixture.Initialize() == rhi::RasterStatus::InvalidDescription);
    fixture.Targets[0].Target = 1;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
}

TEST_CASE("RG2 device capability rejection happens before shader or pipeline creation", "[render-graph]")
{
    GraphFixture fixture{false};
    CHECK(fixture.Initialize() == rhi::RasterStatus::Unsupported);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)] == 0);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Pipeline)] == 0);
}

TEST_CASE("RG2 ready candidates never relabel prior exported pixels", "[render-graph]")
{
    GraphFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetOutputSceneRevision() == 0);
    rhi::reference::Completed = rhi::reference::Submitted;
    CHECK(fixture.Graph.GetOutputSceneRevision() == 1);
    fixture.Items[0].MeshToWorld.Translation.X = 100;
    REQUIRE(fixture.Update(report, renderer::RenderGraphCoveragePolicy::RejectIncomplete, 2) ==
            rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().SceneRevision == 2);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 2);
    CHECK(fixture.Graph.GetOutputSceneRevision() == 1);
    completion = {};
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetOutputSceneRevision() == 0);
    rhi::reference::Completed = rhi::reference::Submitted;
    CHECK(fixture.Graph.GetOutputSceneRevision() == 2);
}

TEST_CASE("RG2 invalid surfaces report ownership failure without pretending preparation is pending", "[render-graph]")
{
    GraphFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    CHECK(fixture.Graph.Render({}, 96, 64, completion) == rhi::RasterStatus::InvalidHandle);
    CHECK(completion.IsNull() == true);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 1);
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
}

TEST_CASE("RG2 a frame whose submission cannot be reserved stays owned and its retry reports no false output",
          "[render-graph]")
{
    GraphFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    // The first draw reserves the frame's submission, so exhaustion fails the recording and EndFrame.
    rhi::reference::Submission = rhi::RasterStatus::CapacityExceeded;
    rhi::SubmissionToken completion;
    CHECK(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::CapacityExceeded);
    CHECK(completion.IsNull() == true);
    CHECK(rhi::reference::Draws == 0);
    rhi::FrameInfo frame;
    CHECK(rhi::GetFrameInfo(fixture.Device, fixture.Surface, frame) == rhi::DeviceStatus::Ready);
    // The graph keeps the open frame: device work refuses until the close is retried.
    CHECK(fixture.Graph.HasOpenFrame() == true);
    CHECK(fixture.Graph.Resize(96, 64) == rhi::RasterStatus::InvalidState);
    CHECK(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::CapacityExceeded);
    CHECK(rhi::GetFrameInfo(fixture.Device, fixture.Surface, frame) == rhi::DeviceStatus::Ready);
    rhi::reference::Submission = rhi::RasterStatus::Ready;
    // The retry closes exactly the owned frame without encoding again and keeps the recording failure.
    CHECK(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::CapacityExceeded);
    CHECK(rhi::GetFrameInfo(fixture.Device, fixture.Surface, frame) == rhi::DeviceStatus::InvalidState);
    CHECK(fixture.Graph.HasOpenFrame() == false);
    CHECK(rhi::reference::Draws == 0);
    rhi::reference::Completed = rhi::reference::Submitted;
    CHECK(fixture.Graph.GetOutputSceneRevision() == 0);
    // The next frame records and publishes normally.
    rhi::SubmissionToken complete;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, complete) == rhi::RasterStatus::Ready);
    CHECK(complete.IsNull() == false);
    CHECK(rhi::reference::Draws == 1);
    rhi::reference::Completed = rhi::reference::Submitted;
    CHECK(fixture.Graph.GetOutputSceneRevision() == 1);
}

TEST_CASE("RG2 offscreen encoding shares one caller-owned frame and tracks its actual producer", "[render-graph]")
{
    GraphFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    REQUIRE(fixture.Graph.GetExportAllocation(0, texture, aspect) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetExport(0, texture, aspect) == rhi::RasterStatus::NotReady);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::InvalidState);
    REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
    REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.HasUnconfirmedEncoding() == true);
    CHECK(fixture.Graph.Poll() == rhi::RasterStatus::InvalidState);
    CHECK(fixture.Graph.GetOutputSceneRevision() == 0);
    CHECK(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::InvalidState);
    rhi::SubmissionToken completion;
    REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
    CHECK(fixture.Update(report) == rhi::RasterStatus::InvalidState);
    REQUIRE(fixture.Graph.ConfirmSubmission(completion) == rhi::RasterStatus::Pending);
    CHECK(fixture.Graph.HasUnconfirmedEncoding() == false);
    CHECK(fixture.Graph.GetOutputSceneRevision() == 0);
    rhi::reference::Completed = rhi::reference::Submitted;
    CHECK(fixture.Graph.GetOutputSceneRevision() == 1);
    REQUIRE(fixture.Graph.GetExport(0, texture, aspect) == rhi::RasterStatus::Ready);
}
TEST_CASE("RG2 untracked external submission invalidates output without replacing its drawable scene", "[render-graph]")
{
    GraphFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
    REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::EndFrame(fixture.Device) == rhi::DeviceStatus::Ready);
    CHECK(fixture.Graph.ConfirmSubmission({}) == rhi::RasterStatus::Failed);
    CHECK(fixture.Graph.GetOutputSceneRevision() == 0);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 1);
}
TEST_CASE("RG2 independent logical depths cannot silently share one private allocation", "[render-graph]")
{
    GraphFixture fixture;
    constexpr usize ALIASED_RESOURCE_COUNT = 3;
    StaticArray<format::Resource, ALIASED_RESOURCE_COUNT> resources{
        {fixture.Resources[0], fixture.Resources[1], fixture.Resources[1]}};
    resources[2].IsExported = 1;
    renderer::RenderGraphPlan plan = fixture.MakePlan();
    plan.Description.ResourceCount = ALIASED_RESOURCE_COUNT;
    plan.Resources = {resources.GetData(), resources.GetSize()};
    CHECK(fixture.Graph.Initialize(fixture.Device, plan, fixture.MakePrograms()) == rhi::RasterStatus::Unsupported);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)] == 0);
}
TEST_CASE("RG2 excluded items do not require their unneeded geometry uploads", "[render-graph]")
{
    GraphFixture fixture;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    fixture.Meshes[0].Geometry = {};
    fixture.Items[0].IsIntentionallyExcluded = true;
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    CHECK(report.Excluded == 2);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Draws == 0);
}
TEST_CASE("RG2 bound techniques pack per-draw uniforms and share equal value sets", "[render-graph]")
{
    GraphFixture fixture;
    fixture.IsBound = true;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    constexpr usize BOUND_ITEM_COUNT = 3;
    StaticArray<float32, UNIFORM_VALUE_COUNT> red{{1, 0, 0, 1}};
    StaticArray<float32, UNIFORM_VALUE_COUNT> blue{{0, 0, 1, .5F}};
    StaticArray<renderer::RenderGraphItem, BOUND_ITEM_COUNT> items{
        {fixture.Items[0], fixture.Items[0], fixture.Items[0]}};
    for (usize i = 0; i < BOUND_ITEM_COUNT; ++i)
    {
        items[i].SourceId = 42 + i;
        items[i].Uniforms = {(i == 2 ? blue : red).GetData(), UNIFORM_VALUE_COUNT};
    }
    const usize buffers = rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Buffer)];
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                 {items.GetData(), items.GetSize()},
                                 {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                 1,
                                 renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                 report) == rhi::RasterStatus::Ready);
    CHECK(report.Covered == 2 * BOUND_ITEM_COUNT);
    // Mesh vertices/indices, two distinct uniform sets and one instance buffer per prepared view.
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Buffer)] == buffers + 2 + 2 + 1);
    const usize shaderCreates = rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)];
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    // Equal values stay one instanced draw; the distinct set is a second packet, never a new shader.
    CHECK(rhi::reference::Draws == 2);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)] == shaderCreates);
}
TEST_CASE("RG2 bound uniform values pack the selected target's reflected layout", "[render-graph]")
{
    GraphFixture fixture;
    fixture.IsBound = true;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    StaticArray<float32, UNIFORM_VALUE_COUNT> values{{.25F, .5F, .75F, 2}};
    fixture.Items[0].Uniforms = {values.GetData(), values.GetSize()};
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    // The reference device is WebGPU: the gain sits at byte 12 of the WGSL block, not Metal's 16.
    bool hasPackedBlock = false;
    for (usize slot = 0; slot < rhi::reference::BufferBytes.GetSize(); ++slot)
    {
        const Array<uint8>& bytes = rhi::reference::BufferBytes[slot];
        if (bytes.GetSize() < WGSL_MATERIAL_BYTES)
        {
            continue;
        }
        StaticArray<float32, UNIFORM_VALUE_COUNT> decoded{};
        for (usize value = 0; value < UNIFORM_VALUE_COUNT; ++value)
        {
            uint8* destination = reinterpret_cast<uint8*>(&decoded[value]);
            for (usize byte = 0; byte < sizeof(float32); ++byte)
            {
                destination[byte] = bytes[value * sizeof(float32) + byte];
            }
        }
        hasPackedBlock = hasPackedBlock == true ||
                         (decoded[0] == .25F && decoded[1] == .5F && decoded[2] == .75F && decoded[3] == 2);
    }
    CHECK(hasPackedBlock == true);
}
TEST_CASE("RG2 bound uniform admission rejects incomplete values and mismatched interfaces", "[render-graph]")
{
    GraphFixture fixture;
    fixture.IsBound = true;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    // Missing, short and nonfinite values reject before any preparation.
    CHECK(fixture.Update(report) == rhi::RasterStatus::InvalidDescription);
    StaticArray<float32, UNIFORM_VALUE_COUNT> values{{1, 1, 1, 1}};
    fixture.Items[0].Uniforms = {values.GetData(), UNIFORM_VALUE_COUNT - 1};
    CHECK(fixture.Update(report) == rhi::RasterStatus::InvalidDescription);
    values[1] = std::numeric_limits<float32>::infinity();
    fixture.Items[0].Uniforms = {values.GetData(), values.GetSize()};
    CHECK(fixture.Update(report) == rhi::RasterStatus::InvalidDescription);
    // An excluded item may omit its values.
    fixture.Items[0].Uniforms = {};
    fixture.Items[0].IsIntentionallyExcluded = true;
    CHECK(fixture.Update(report) == rhi::RasterStatus::Ready);
    fixture.Graph.Reset();
    // A stage range that differs from the plan's largest carried block is a different interface.
    fixture.MaterialBindings[0].MinSize = WGSL_MATERIAL_BYTES;
    CHECK(fixture.Initialize() == rhi::RasterStatus::Unsupported);
    fixture.MaterialBindings[0].MinSize = METAL_MATERIAL_BYTES;
    // Values supplied to an unbound plan are not silently ignored.
    GraphFixture unbound;
    REQUIRE(unbound.Initialize() == rhi::RasterStatus::Ready);
    unbound.Items[0].Uniforms = {values.GetData(), values.GetSize()};
    values[1] = 1;
    CHECK(unbound.Update(report) == rhi::RasterStatus::InvalidDescription);
}
TEST_CASE("RG2 bound plans reject malformed or incomplete target layouts before GPU setup", "[render-graph]")
{
    GraphFixture fixture;
    fixture.IsBound = true;
    // A binding for a technique no pass uses is not admitted.
    fixture.UniformBindings[0].Program = format::Technique::DepthOnly;
    CHECK(fixture.Initialize() == rhi::RasterStatus::InvalidDescription);
    fixture.UniformBindings[0].Program = format::Technique::ColorAndDepth;
    // Unused capacity may have a zero stage; an active record must never publish it.
    fixture.UniformBindings[0].Stages = static_cast<format::Visibility>(0);
    CHECK(fixture.Initialize() == rhi::RasterStatus::InvalidDescription);
    fixture.UniformBindings[0].Stages = format::Visibility::Fragment;
    // A field outside its block is malformed.
    fixture.UniformFields[1].ByteOffset = WGSL_MATERIAL_BYTES;
    CHECK(fixture.Initialize() == rhi::RasterStatus::InvalidDescription);
    fixture.UniformFields[1].ByteOffset = 12;
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)] == 0);
    // The WebGPU device needs WGSL layout records; another target's offsets are never reinterpreted.
    fixture.UniformBlocks[0].Target = format::ShaderTarget::Spirv;
    fixture.UniformFields[0].Target = format::ShaderTarget::Spirv;
    fixture.UniformFields[1].Target = format::ShaderTarget::Spirv;
    CHECK(fixture.Initialize() == rhi::RasterStatus::Unsupported);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)] == 0);
}
TEST_CASE("RG2 bound techniques bound distinct value sets per extraction", "[render-graph]")
{
    GraphFixture fixture;
    fixture.IsBound = true;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    constexpr usize MANY_ITEM_COUNT = format::MAX_UNIFORM_SETS + 1;
    StaticArray<StaticArray<float32, UNIFORM_VALUE_COUNT>, MANY_ITEM_COUNT> values{};
    StaticArray<renderer::RenderGraphItem, MANY_ITEM_COUNT> items{};
    for (usize i = 0; i < MANY_ITEM_COUNT; ++i)
    {
        values[i] = {{static_cast<float32>(i) / MANY_ITEM_COUNT, 0, 0, 1}};
        items[i] = fixture.Items[0];
        items[i].SourceId = 100 + i;
        items[i].Uniforms = {values[i].GetData(), UNIFORM_VALUE_COUNT};
    }
    renderer::RenderGraphReport report;
    CHECK(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                               {items.GetData(), items.GetSize()},
                               {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                               1,
                               renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                               report) == rhi::RasterStatus::CapacityExceeded);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 0);
}
TEST_CASE("RG2 an explicitly authored masked technique covers masked items only", "[render-graph]")
{
    GraphFixture fixture;
    fixture.Passes[0].Program = format::Technique::MaskedColorAndDepth;
    REQUIRE(fixture.Initialize() == rhi::RasterStatus::Ready);
    fixture.Items[0].Coverage = renderer::RenderGraphMaterial::Masked;
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    CHECK(report.Covered == 2);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Draws == 1);
    // Opaque and transparent items need their own route; masked coverage is not a substitute.
    for (const renderer::RenderGraphMaterial material :
         {renderer::RenderGraphMaterial::Opaque, renderer::RenderGraphMaterial::Transparent})
    {
        fixture.Items[0].Coverage = material;
        CHECK(fixture.Update(report, renderer::RenderGraphCoveragePolicy::RejectIncomplete, 2) ==
              rhi::RasterStatus::Unsupported);
        CHECK(report.Unsupported == 2);
        CHECK(fixture.Graph.GetCoverage()[0].Reason == renderer::RenderGraphReason::Material);
    }
    // A masked-only graph has no flat-color context for diagnostic markers.
    fixture.Items[0].Coverage = renderer::RenderGraphMaterial::Opaque;
    REQUIRE(fixture.Update(report, renderer::RenderGraphCoveragePolicy::DiagnosticColor, 3) ==
            rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetCoverage()[0].HasDiagnosticRoute == false);
}
TEST_CASE("RG2 opaque and masked passes share a view without conflicting coverage", "[render-graph]")
{
    GraphFixture fixture;
    constexpr usize MIXED_PASS_COUNT = 2;
    StaticArray<format::Pass, MIXED_PASS_COUNT> passes{{fixture.Passes[0], fixture.Passes[0]}};
    passes[1].Program = format::Technique::MaskedColorAndDepth;
    passes[1].ColorLoad = format::Load::Load;
    passes[1].DepthLoad = format::Load::Load;
    renderer::RenderGraphPlan plan = fixture.MakePlan();
    plan.Description.PassCount = MIXED_PASS_COUNT;
    plan.Passes = {passes.GetData(), passes.GetSize()};
    REQUIRE(fixture.Graph.Initialize(fixture.Device, plan, fixture.MakePrograms()) == rhi::RasterStatus::Ready);
    constexpr usize MIXED_ITEM_COUNT = 2;
    StaticArray<renderer::RenderGraphItem, MIXED_ITEM_COUNT> items{{fixture.Items[0], fixture.Items[0]}};
    items[1].SourceId = 43;
    items[1].Coverage = renderer::RenderGraphMaterial::Masked;
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                 {items.GetData(), items.GetSize()},
                                 {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                 1,
                                 renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                 report) == rhi::RasterStatus::Ready);
    CHECK(report.Covered == 4);
    CHECK(report.Conflicting == 0);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    // Each family draws only its own items.
    CHECK(rhi::reference::Draws == 2);
}
TEST_CASE("RG2 masked depth needs its own authored coverage function and matching geometry", "[render-graph]")
{
    GraphFixture fixture;
    constexpr usize DEPTH_PASS_COUNT = 2;
    StaticArray<format::Pass, DEPTH_PASS_COUNT> passes{{fixture.Passes[0], fixture.Passes[0]}};
    for (format::Pass& pass : passes)
    {
        pass.Color = format::ABSENT;
        pass.ColorLoad = format::Load::Discard;
        pass.ColorStore = format::Store::Discard;
    }
    passes[0].Program = format::Technique::DepthOnly;
    passes[1].Program = format::Technique::MaskedDepthOnly;
    passes[1].DepthLoad = format::Load::Load;
    fixture.Resources[0].IsExported = 0;
    fixture.Resources[1].IsExported = 1;
    fixture.Targets[0].Target = 1;
    renderer::RenderGraphPlan plan = fixture.MakePlan();
    plan.Description.PassCount = DEPTH_PASS_COUNT;
    plan.Passes = {passes.GetData(), passes.GetSize()};
    renderer::RenderGraphPrograms programs = fixture.MakePrograms();
    REQUIRE(fixture.Graph.Initialize(fixture.Device, plan, programs) == rhi::RasterStatus::Ready);
    fixture.Graph.Reset();
    // The opaque void depth function never stands in for masked coverage.
    programs.MaskedDepthFragment = programs.DepthFragment;
    CHECK(fixture.Graph.Initialize(fixture.Device, plan, programs) == rhi::RasterStatus::Unsupported);
    programs = fixture.MakePrograms();
    // A masked pre-Z needs the masked color technique's exact geometry stage.
    passes[1].Program = format::Technique::MaskedColorAndDepth;
    passes[1].Color = 0;
    passes[1].ColorLoad = format::Load::Clear;
    passes[1].ColorStore = format::Store::Store;
    passes[0].Program = format::Technique::MaskedDepthOnly;
    programs.MaskedDepthVertex.Artifact.Wgsl = "other geometry fixture";
    CHECK(fixture.Graph.Initialize(fixture.Device, plan, programs) == rhi::RasterStatus::Unsupported);
    CHECK(fixture.Graph.Initialize(fixture.Device, plan, fixture.MakePrograms()) == rhi::RasterStatus::Ready);
}

TEST_CASE("view-relative resource resolution is bounded and independent of graph instances", "[render-graph][size]")
{
    format::Resource source{640, 480, format::Aspect::Color, 0, 0, 1, 1, 2};
    format::Resource first{};
    format::Resource second{};
    REQUIRE(renderer::ResolveRenderGraphResource(source, 193, 129, first) == rhi::RasterStatus::Ready);
    CHECK(first.Width == 97);
    CHECK(first.Height == 65);
    REQUIRE(renderer::ResolveRenderGraphResource(source, 3840, 2160, second) == rhi::RasterStatus::Ready);
    CHECK(second.Width == 1920);
    CHECK(second.Height == 1080);
    CHECK(first.Width == 97);
    CHECK(source.Width == 640);
    CHECK(renderer::ResolveRenderGraphResource(source, 0, 129, first) == rhi::RasterStatus::NotReady);
    CHECK(first.Width == 97);
    CHECK(renderer::ResolveRenderGraphResource(source, ~uint32{0}, ~uint32{0}, first) ==
          rhi::RasterStatus::CapacityExceeded);
    CHECK(first.Height == 65);
    source.ViewDenominator = 0;
    CHECK(renderer::ResolveRenderGraphResource(source, 1, 1, first) == rhi::RasterStatus::InvalidDescription);
    source.ViewDenominator = 4;
    REQUIRE(renderer::ResolveRenderGraphResource(source, 1, 1, first) == rhi::RasterStatus::Ready);
    CHECK(first.Width == 1);
    CHECK(first.Height == 1);
    source.ViewNumerator = 0;
    REQUIRE(renderer::ResolveRenderGraphResource(source, 0, 0, first) == rhi::RasterStatus::Ready);
    CHECK(first.Width == 640); // Fixed-resolution export ignores the drawable view.
}

TEST_CASE("resize publishes resources with a ready scene and creates no shader or pipeline", "[render-graph][size]")
{
    GraphFixture fixture;
    for (format::Resource& resource : fixture.Resources)
    {
        resource.ViewNumerator = 1;
        resource.ViewDenominator = 2;
    }
    REQUIRE(fixture.Graph.Initialize(fixture.Device, fixture.MakePlan(), fixture.MakePrograms(), nullptr, 192, 128) ==
            rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    rhi::reference::Completed = rhi::reference::Submitted;
    const usize shaders = rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)];
    const usize pipelines = rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Pipeline)];
    REQUIRE(fixture.Graph.Resize(193, 129) == rhi::RasterStatus::Pending);
    REQUIRE(fixture.Graph.HasPendingResize() == true);
    format::Resource drawing{};
    REQUIRE(fixture.Graph.GetResourceDescription(0, drawing) == true);
    CHECK(drawing.Width == 96);
    rhi::TextureHandle oldOutput;
    rhi::TextureAspect aspect;
    REQUIRE(fixture.Graph.GetExport(0, oldOutput, aspect) == rhi::RasterStatus::Ready);
    // Same request does not discard pending preparation or allocate again.
    const usize textures = rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Texture)];
    CHECK(fixture.Graph.Resize(193, 129) == rhi::RasterStatus::Pending);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Texture)] == textures);
    CHECK(fixture.Graph.Resize(0, 0) == rhi::RasterStatus::NotReady);
    // A newer request supersedes it; a failed request cannot later publish the older dimensions.
    REQUIRE(fixture.Graph.Resize(401, 301) == rhi::RasterStatus::Pending);
    CHECK(fixture.Graph.Resize(~uint32{0}, 301) == rhi::RasterStatus::CapacityExceeded);
    CHECK(fixture.Graph.HasPendingResize() == false);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 1);
    REQUIRE(fixture.Graph.GetExport(0, oldOutput, aspect) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Graph.Resize(193, 129) == rhi::RasterStatus::Pending);
    fixture.Cameras[0].Preparation.Traversal = format::CameraTraversal::Compact;
    fixture.Cameras[0].WorldToClip.Columns[3].X = 5;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready); // Same World revision, new resolution.
    const renderer::CameraPreparationReport resized =
        fixture.Graph.GetSceneParticipationReport(renderer::SceneExtraction::Drawing).Passes[0].Preparation;
    CHECK(resized.Traversal == format::CameraTraversal::Compact);
    CHECK(resized.InputCount == ITEM_COUNT);
    CHECK(resized.Retained == 0);
    CHECK(fixture.Graph.HasPendingResize() == false);
    REQUIRE(fixture.Graph.GetResourceDescription(0, drawing) == true);
    CHECK(drawing.Width == 97);
    CHECK(drawing.Height == 65);
    REQUIRE(fixture.Graph.GetResourceDescription(1, drawing) == true);
    CHECK(drawing.Width == 97);
    CHECK(fixture.Graph.GetExport(0, oldOutput, aspect) == rhi::RasterStatus::NotReady);
    completion = {};
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)] == shaders);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Pipeline)] == pipelines);
}

TEST_CASE("pending resize and failed attachment creation preserve the drawable output", "[render-graph][size]")
{
    GraphFixture fixture;
    for (format::Resource& resource : fixture.Resources)
    {
        resource.ViewNumerator = 1;
    }
    REQUIRE(fixture.Graph.Initialize(fixture.Device, fixture.MakePlan(), fixture.MakePrograms(), nullptr, 96, 64) ==
            rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    rhi::reference::Completed = rhi::reference::Submitted;
    rhi::reference::Next = rhi::RasterStatus::OutOfMemory;
    CHECK(fixture.Graph.Resize(193, 129) == rhi::RasterStatus::OutOfMemory);
    rhi::reference::Next = rhi::RasterStatus::Ready;
    rhi::TextureHandle output;
    rhi::TextureAspect aspect;
    CHECK(fixture.Graph.GetExport(0, output, aspect) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Graph.Resize(193, 129) == rhi::RasterStatus::Pending);
    rhi::reference::Next = rhi::RasterStatus::Pending;
    REQUIRE(fixture.Update(report, renderer::RenderGraphCoveragePolicy::RejectIncomplete, 2) ==
            rhi::RasterStatus::Pending);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 1);
    CHECK(fixture.Graph.GetExport(0, output, aspect) == rhi::RasterStatus::Ready);
    rhi::reference::Next = rhi::RasterStatus::Ready;
    for (usize i = 0; i < rhi::reference::PendingCount; ++i)
    {
        rhi::internal::RasterComplete(rhi::reference::PendingRequests[i], rhi::RasterStatus::Ready);
    }
    REQUIRE(fixture.Graph.Poll() == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 2);
    format::Resource drawing{};
    REQUIRE(fixture.Graph.GetResourceDescription(0, drawing) == true);
    CHECK(drawing.Width == 193);
    completion = {};
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    rhi::reference::Completed = rhi::reference::Submitted;
    REQUIRE(fixture.Graph.Resize(257, 193) == rhi::RasterStatus::Pending);
    rhi::reference::Next = rhi::RasterStatus::Pending;
    REQUIRE(fixture.Update(report, renderer::RenderGraphCoveragePolicy::RejectIncomplete, 3) ==
            rhi::RasterStatus::Pending);
    rhi::reference::Next = rhi::RasterStatus::Ready;
    for (usize i = 0; i < rhi::reference::PendingCount; ++i)
    {
        rhi::internal::RasterComplete(rhi::reference::PendingRequests[i], rhi::RasterStatus::Failed);
    }
    CHECK(fixture.Graph.Poll() == rhi::RasterStatus::Failed);
    CHECK(fixture.Graph.HasPendingResize() == false);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 2);
    CHECK(fixture.Graph.GetExport(0, output, aspect) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Graph.GetResourceDescription(0, drawing) == true);
    CHECK(drawing.Width == 193);
}

TEST_CASE("Graph storage allocates distinct zeroed buffers and preserves them until reset", "[render-graph][storage]")
{
    GraphFixture fixture;
    // The reference backend retains bytes from earlier devices for retirement tests.
    // This fresh device has no buffers; discard stale snapshots before checking uploads.
    for (usize slot = 0; slot < rhi::reference::BufferBytes.GetSize(); ++slot)
    {
        rhi::reference::BufferBytes[slot].Clear();
    }
    constexpr usize BUFFER_COUNT = 2;
    constexpr uint32 STRIDE = 32;
    constexpr uint32 WIDTH = 3;
    constexpr uint32 HEIGHT = 2;
    constexpr usize PIXEL_BYTES = usize{WIDTH} * HEIGHT * STRIDE;
    constexpr usize FIXED_BYTES = usize{2} * STRIDE;
    const StaticArray<format::StorageBuffer, BUFFER_COUNT> descriptions{
        {{format::FIRST_STORAGE_SLOT, STRIDE, 0, 0}, {format::FIRST_STORAGE_SLOT + 1, STRIDE, 2, 1}}};
    renderer::internal::RenderGraphStorage storage;
    REQUIRE(storage.Initialize(fixture.Device,
                               {descriptions.GetData(), descriptions.GetSize()},
                               WIDTH,
                               HEIGHT,
                               {PIXEL_BYTES, PIXEL_BYTES + FIXED_BYTES}) == rhi::RasterStatus::Ready);
    CHECK(storage.GetCount() == BUFFER_COUNT);
    CHECK(storage.GetBytes() == PIXEL_BYTES + FIXED_BYTES);
    const rhi::RasterBindingResource first = storage.GetBinding(0);
    const rhi::RasterBindingResource second = storage.GetBinding(1);
    CHECK(first.Size == PIXEL_BYTES);
    CHECK(second.Size == FIXED_BYTES);
    CHECK(first.Binding == format::FIRST_STORAGE_SLOT);
    CHECK(second.Binding == format::FIRST_STORAGE_SLOT + 1);
    usize bufferCount = 0;
    for (usize slot = 0; slot < rhi::reference::BufferBytes.GetSize(); ++slot)
    {
        const Array<uint8>& bytes = rhi::reference::BufferBytes[slot];
        if (bytes.GetSize() == PIXEL_BYTES || bytes.GetSize() == FIXED_BYTES)
        {
            ++bufferCount;
            for (const uint8 value : bytes)
            {
                CHECK(value == 0);
            }
        }
    }
    CHECK(bufferCount == BUFFER_COUNT);
    rhi::OrderedGraph graph;
    REQUIRE(rhi::CreateOrderedGraph(fixture.Device, graph) == rhi::RasterStatus::Ready);
    StaticArray<rhi::GraphUse, BUFFER_COUNT> uses;
    REQUIRE(storage.AppendUses(graph, {uses.GetData(), uses.GetSize()}) == rhi::RasterStatus::Ready);
    CHECK(uses[0].Access == rhi::GraphAccessMode::StorageReadWrite);
    CHECK(uses[1].Access == rhi::GraphAccessMode::StorageRead);
    REQUIRE(rhi::DiscardOrderedGraph(fixture.Device, graph) == rhi::RasterStatus::Ready);
    REQUIRE(storage.Poll() == rhi::RasterStatus::Ready);
    CHECK(storage.GetBinding(0).Size == first.Size);
    storage.Reset();
    CHECK(storage.GetBytes() == 0);
    CHECK(storage.GetCount() == 0);
    CHECK(rhi::GetStatus(fixture.Device, first.Buffer) == rhi::RasterStatus::InvalidHandle);
}

TEST_CASE("Graph storage rejects invalid descriptors and budgets before allocation", "[render-graph][storage]")
{
    GraphFixture fixture;
    constexpr uint32 STRIDE = 32;
    constexpr usize BUDGET = 1024;
    renderer::internal::RenderGraphStorage storage;
    format::StorageBuffer description{format::FIRST_STORAGE_SLOT, STRIDE, 2, 0};
    REQUIRE(storage.Initialize(fixture.Device, {&description, 1}, 1, 1, {STRIDE, BUDGET}) ==
            rhi::RasterStatus::CapacityExceeded);
    REQUIRE(storage.Initialize(fixture.Device, {&description, 1}, 1, 1, {BUDGET, STRIDE}) ==
            rhi::RasterStatus::CapacityExceeded);
    description.Stride = 0;
    CHECK(storage.Initialize(fixture.Device, {&description, 1}, 1, 1, {BUDGET, BUDGET}) ==
          rhi::RasterStatus::InvalidDescription);
    description.Stride = STRIDE;
    description.Slot = format::FIRST_STORAGE_SLOT - 1;
    CHECK(storage.Initialize(fixture.Device, {&description, 1}, 1, 1, {BUDGET, BUDGET}) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(storage.GetCount() == 0);
    CHECK(storage.GetBytes() == 0);
}

TEST_CASE("independent opaque shader pairs draw both retained passes", "[render-graph]")
{
    GraphFixture fixture;
    constexpr usize MULTI_RESOURCE_COUNT = RESOURCE_COUNT * 2;
    constexpr usize MULTI_PASS_COUNT = PASS_COUNT * 2;
    constexpr format::Technique GBUFFER_PROGRAM = static_cast<format::Technique>(format::LEGACY_TECHNIQUE_COUNT);
    StaticArray<format::Resource, MULTI_RESOURCE_COUNT> resources{};
    for (usize i = 0; i < RESOURCE_COUNT; ++i)
    {
        resources[i] = fixture.Resources[i];
        resources[i + RESOURCE_COUNT] = fixture.Resources[i];
        resources[i + RESOURCE_COUNT].Backing += RESOURCE_COUNT;
    }
    StaticArray<format::Pass, MULTI_PASS_COUNT> passes{{fixture.Passes[0], fixture.Passes[0]}};
    passes[0].AllowsRepeatedCoverage = 1;
    passes[1].AllowsRepeatedCoverage = 1;
    passes[1].Program = GBUFFER_PROGRAM;
    passes[1].Color += RESOURCE_COUNT;
    passes[1].Depth += RESOURCE_COUNT;
    renderer::RenderGraphPlan plan = fixture.MakePlan();
    plan.Description.ResourceCount = MULTI_RESOURCE_COUNT;
    plan.Description.PassCount = MULTI_PASS_COUNT;
    plan.Resources = {resources.GetData(), resources.GetSize()};
    plan.Passes = {passes.GetData(), passes.GetSize()};
    renderer::RenderGraphPrograms programs = fixture.MakePrograms();
    programs.AdditionalRasterStages[0] = programs.ColorVertex;
    programs.AdditionalRasterStages[1] = programs.ColorFragment;
    programs.AdditionalRasterStages[1].Artifact.Wgsl = "independent gbuffer fragment fixture";
    REQUIRE(fixture.Graph.Initialize(fixture.Device, plan, programs) == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    CHECK(report.Conflicting == 0);
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Draws == MULTI_PASS_COUNT);
}

TEST_CASE("pixel buffer resolution follows RenderSize and preserves outputs on capacity failure",
          "[render-graph][size]")
{
    format::Resource resource{640 * 480 * 64, 1, format::Aspect::Buffer, 0, 0, 0, 1, 2, 64};
    format::Resource resolved{};
    REQUIRE(renderer::ResolveRenderGraphResource(resource, 193, 129, resolved) == rhi::RasterStatus::Ready);
    CHECK(resolved.Width == 97 * 65 * 64);
    CHECK(resolved.Height == 1);
    CHECK(resolved.BytesPerPixel == 64);
    const uint32 retained = resolved.Width;
    CHECK(renderer::ResolveRenderGraphResource(resource, 0, 129, resolved) == rhi::RasterStatus::NotReady);
    CHECK(resolved.Width == retained);
    resource.ViewDenominator = 1;
    CHECK(renderer::ResolveRenderGraphResource(resource, 3840, 2160, resolved) == rhi::RasterStatus::CapacityExceeded);
    CHECK(resolved.Width == retained);
    resource.BytesPerPixel = 3;
    CHECK(renderer::ResolveRenderGraphResource(resource, 64, 64, resolved) == rhi::RasterStatus::InvalidDescription);
    CHECK(resolved.Width == retained);
    resource.BytesPerPixel = 0;
    CHECK(renderer::ResolveRenderGraphResource(resource, 64, 64, resolved) == rhi::RasterStatus::InvalidDescription);
    resource.ViewNumerator = 0;
    REQUIRE(renderer::ResolveRenderGraphResource(resource, 1, 1, resolved) == rhi::RasterStatus::Ready);
    CHECK(resolved.Width == resource.Width);
}

namespace
{
renderer::RenderGraphPrograms MakeForwardPrograms(const GraphFixture& fixture)
{
    renderer::RenderGraphPrograms programs = fixture.MakePrograms();
    const StaticArray<rhi::RasterShaderDescription*, format::FORWARD_STAGE_ROLE_COUNT> descriptions{
        {&programs.ForwardVertex,
         &programs.ForwardFragment,
         &programs.ForwardShadow,
         &programs.LightingVertex,
         &programs.LightingFragment,
         &programs.LightingShadow},
    };
    for (usize i = 0; i < descriptions.GetSize(); ++i)
    {
        const format::StageRole role = static_cast<format::StageRole>(format::FORWARD_STAGE_ROLE_FIRST + i);
        rhi::RasterShaderDescription& description = *descriptions[i];
        renderer::SetRenderGraphForwardInterface(description, role);
        description.Artifact.Wgsl = "forward material fixture";
        description.Artifact.WgslEntry = "ForwardMain";
    }
    return programs;
}
} // namespace
TEST_CASE("forward scene generations publish together and retain reusable resources", "[render-graph][forward-lit]")
{
    GraphFixture fixture;
    const renderer::RenderGraphPrograms programs = MakeForwardPrograms(fixture);
    const auto settle = [&](rhi::RasterStatus status) {
        for (usize attempt = 0; attempt < 100 && status == rhi::RasterStatus::Pending; ++attempt)
        {
            for (rhi::RasterStatus& transfer : rhi::reference::Transfers[0])
            {
                transfer = rhi::RasterStatus::Ready;
            }
            for (usize request = 0; request < rhi::reference::PendingCount; ++request)
            {
                rhi::internal::RasterComplete(rhi::reference::PendingRequests[request], rhi::RasterStatus::Ready);
            }
            REQUIRE(rhi::PollLifetime(fixture.Device) == rhi::RasterStatus::Ready);
            status = fixture.Graph.Poll();
        }
        return status;
    };
    REQUIRE(settle(fixture.Graph.Initialize(fixture.Device, fixture.MakePlan(), programs)) == rhi::RasterStatus::Ready);
    const StaticArray<math::Vector3, VERTEX_COUNT> normals{{{0, 0, 1}, {0, 0, 1}, {0, 0, 1}}};
    fixture.Meshes[0].Geometry.Normals = normals.GetData();
    const uint32 materialIndex = 0;
    fixture.Meshes[0].MaterialBindings = {&materialIndex, 1};
    renderer::SceneShaderMaterial material;
    material.Emission = {1, 0, 0};
    StaticArray<uint8, TEXEL_BYTES> pixels{{255, 255, 255, 255}};
    material.ColorTexture = {pixels.GetData(), pixels.GetSize(), pixels.GetSize(), 1, 1, rhi::RasterFormat::Rgba8Unorm};
    renderer::SceneShaderInputs inputs;
    inputs.Materials = {&material, 1};
    renderer::RenderGraphSceneRevisions revisions{1, 1, 1, 1, 1};
    renderer::RenderGraphReport report;
    const auto update = [&](uint64 revision) {
        return fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                    {fixture.Items.GetData(), fixture.Items.GetSize()},
                                    {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                    revision,
                                    renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                    report,
                                    &inputs,
                                    0,
                                    revisions);
    };
    REQUIRE(settle(update(1)) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().Resources.CreatedMeshes == 1);
    CHECK(fixture.Graph.GetReport().Resources.CreatedTextures == 1);
    // A camera-only update uses the explicit domain promises and creates no new asset bindings.
    fixture.Cameras[0].WorldToClip.Columns[3].X = .1F;
    REQUIRE(update(2) == rhi::RasterStatus::Pending);
    REQUIRE(fixture.Graph.Poll() == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().Resources.ReusedMeshes == 0);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 2);
    // Delayed material setup must retain generation two until every replacement is ready.
    revisions.Materials = 2;
    material.Emission = {0, 1, 0};
    rhi::reference::Next = rhi::RasterStatus::Pending;
    REQUIRE(update(3) == rhi::RasterStatus::Pending);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 2);
    CHECK(fixture.Graph.GetReport().Resources.CreatedMeshes == 1);
    CHECK(fixture.Graph.GetReport().Resources.CreatedTextures == 1);
    rhi::reference::Next = rhi::RasterStatus::Ready;
    REQUIRE(settle(rhi::RasterStatus::Pending) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 3);
    // A genuinely new texture has distinct content even at the same caller address.
    revisions.Materials = 3;
    pixels[0] = 0;
    rhi::reference::Next = rhi::RasterStatus::Failed;
    CHECK(update(4) == rhi::RasterStatus::Failed);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 3);
    rhi::reference::Next = rhi::RasterStatus::Ready;
    REQUIRE(settle(update(5)) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().Resources.CreatedTextures == 2);
    CHECK(fixture.Graph.GetReport().Resources.CreatedMeshes == 1);
    // Partial domain identities reject rather than allowing accidental camera-only reuse.
    revisions.Geometry = 0;
    CHECK(update(6) == rhi::RasterStatus::InvalidDescription);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 5);
    // Two material slots split the index stream, while the first triangle reuses the original mesh.
    revisions = {};
    constexpr usize TWO_TRIANGLE_INDEX_COUNT = INDEX_COUNT * 2;
    const StaticArray<uint32, TWO_TRIANGLE_INDEX_COUNT> indices{{0, 1, 2, 0, 2, 1}};
    const StaticArray<uint32, 2> slots{{0, 1}};
    const StaticArray<uint32, 2> bindings{{0, 1}};
    StaticArray<renderer::SceneShaderMaterial, 2> materials{{material, material}};
    materials[1].Emission = {0, 0, 1};
    fixture.Meshes[0].Geometry.Indices = indices.GetData();
    fixture.Meshes[0].Geometry.IndexCount = indices.GetSize();
    fixture.Meshes[0].MaterialSlots = {slots.GetData(), slots.GetSize()};
    fixture.Meshes[0].MaterialBindings = {bindings.GetData(), bindings.GetSize()};
    inputs.Materials = {materials.GetData(), materials.GetSize()};
    REQUIRE(settle(update(7)) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetReport().Resources.CreatedMeshes == 2);
    CHECK(fixture.Graph.GetReport().Resources.CreatedTextures == 2);
    // A terminal asynchronous resource must be replaceable when the caller retries its bytes.
    pixels[1] = 0;
    materials[0].ColorTexture.Bytes = pixels.GetData();
    rhi::reference::Next = rhi::RasterStatus::Pending;
    REQUIRE(update(8) == rhi::RasterStatus::Pending);
    for (usize request = 0; request < rhi::reference::PendingCount; ++request)
    {
        rhi::internal::RasterComplete(rhi::reference::PendingRequests[request], rhi::RasterStatus::Failed);
    }
    REQUIRE(fixture.Graph.Poll() == rhi::RasterStatus::Failed);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 7);
    rhi::reference::Next = rhi::RasterStatus::Ready;
    REQUIRE(settle(update(9)) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 9);
}

namespace
{
/// A strip of triangles whose owner lists its changes, drawn by a forward scene graph.
struct IdentifiedMeshFixture final
{
    static constexpr usize TRIANGLES = 60;

    GraphFixture Graph;
    Array<math::Vector3> Positions;
    Array<math::Vector3> Normals;
    Array<uint32> Indices;
    Array<renderer::RenderGraphMeshRange> ChangedVertices;
    Array<renderer::RenderGraphMeshRange> ChangedIndices;
    renderer::RenderGraphMeshContent Content;
    renderer::SceneShaderMaterial Material;
    renderer::SceneShaderInputs Inputs;
    renderer::RenderGraphSceneRevisions Revisions{1, 1, 1, 1, 1};
    renderer::RenderGraphReport Report;
    uint32 MaterialIndex = 0;
    uint64 SceneRevision = 0;
    bool HasPositionStorage = true; ///< False submits the counts without the positions.
    bool HasIndexStorage = true;    ///< False submits the counts without the indices.

    IdentifiedMeshFixture()
    {
        Material.Emission = {1, 0, 0};
        Inputs.Materials = {&Material, 1};
        REQUIRE(settle(Graph.Graph.Initialize(Graph.Device, Graph.MakePlan(), MakeForwardPrograms(Graph))) ==
                rhi::RasterStatus::Ready);
        for (usize triangle = 0; triangle < TRIANGLES; ++triangle)
        {
            addTriangle();
        }
        Content.Identity = renderer::MakeRenderGraphMeshIdentity();
        Content.Revision = 1;
        Content.BaseRevision = 1;
    }
    /// Move one vertex, or append a triangle, as a new revision with its runs.
    void Change(bool shouldAppend = false)
    {
        ++Content.Revision;
        uint32 firstVertex = 0;
        if (shouldAppend == true)
        {
            firstVertex = static_cast<uint32>(Positions.GetSize());
            addTriangle();
        }
        Positions[firstVertex].X += 0.01F;
        constexpr uint32 CORNERS = 3;
        REQUIRE(ChangedVertices.TryAdd(
        {
            .First = firstVertex,
            .Count = CORNERS,
            .Revision = Content.Revision,
        }) == true);
        REQUIRE(ChangedIndices.TryAdd(
        {
            .First = firstVertex,
            .Count = CORNERS,
            .Revision = Content.Revision,
        }) == true);
        ++Revisions.Geometry;
    }
    [[nodiscard]] rhi::RasterStatus Update()
    {
        renderer::RenderGraphMesh& mesh = Graph.Meshes[0];
        mesh.Geometry.Positions = HasPositionStorage == true ? Positions.GetData() : nullptr;
        mesh.Geometry.VertexCount = Positions.GetSize();
        mesh.Geometry.Normals = Normals.GetData();
        mesh.Geometry.Indices = HasIndexStorage == true ? Indices.GetData() : nullptr;
        mesh.Geometry.IndexCount = Indices.GetSize();
        mesh.MaterialBindings = {&MaterialIndex, 1};
        mesh.Content = Content;
        mesh.Content.Vertices = ChangedVertices.AsView();
        mesh.Content.Indices = ChangedIndices.AsView();
        ++SceneRevision;
        return settle(Graph.Graph.Update({Graph.Meshes.GetData(), Graph.Meshes.GetSize()},
                                         {Graph.Items.GetData(), Graph.Items.GetSize()},
                                         {Graph.Cameras.GetData(), Graph.Cameras.GetSize()},
                                         SceneRevision,
                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                         Report,
                                         &Inputs,
                                         0,
                                         Revisions));
    }
    /// Draw a frame. The GPU finishes it when a test sets reference::Completed.
    void Draw()
    {
        rhi::SubmissionToken completion;
        REQUIRE(Graph.Graph.Render(Graph.Surface, 64, 64, completion) == rhi::RasterStatus::Ready);
    }
    [[nodiscard]] renderer::RenderGraphSceneResourceReport GetResources() const
    {
        return Graph.Graph.GetReport().Resources;
    }
    /// Whether a buffer holds the current mesh in its first bytes: positions in every vertex, and every index.
    [[nodiscard]] bool HasCurrentCopy() const
    {
        const auto hasPositions = [&](const Array<uint8>& bytes) -> bool {
            constexpr usize STRIDE = sizeof(renderer::internal::Vertex);
            bool isEqual = bytes.GetSize() >= Positions.GetSize() * STRIDE;
            for (usize vertex = 0; isEqual == true && vertex < Positions.GetSize(); ++vertex)
            {
                math::Vector3 position;
                std::memcpy(&position, bytes.GetData() + vertex * STRIDE, sizeof(position));
                isEqual = position == Positions[vertex];
            }
            return isEqual;
        };
        const auto hasIndices = [&](const Array<uint8>& bytes) -> bool {
            const usize size = Indices.GetSize() * sizeof(uint32);
            return bytes.GetSize() >= size && std::memcmp(bytes.GetData(), Indices.GetData(), size) == 0;
        };
        bool hasVertexCopy = false;
        bool hasIndexCopy = false;
        for (const Array<uint8>& bytes : rhi::reference::BufferBytes)
        {
            hasVertexCopy = hasVertexCopy == true || hasPositions(bytes) == true;
            hasIndexCopy = hasIndexCopy == true || hasIndices(bytes) == true;
        }
        return hasVertexCopy == true && hasIndexCopy == true;
    }

private:
    void addTriangle()
    {
        const float32 offset = static_cast<float32>(Positions.GetSize()) / 1024;
        const StaticArray<math::Vector3, 3> corners{{{offset, 0, 0}, {offset, 0.5F, 0}, {offset + 0.1F, 0, 0}}};
        for (const math::Vector3& corner : corners)
        {
            REQUIRE(Indices.TryAdd(static_cast<uint32>(Positions.GetSize())) == true);
            REQUIRE(Positions.TryAdd(corner) == true);
            REQUIRE(Normals.TryAdd({0, 0, 1}) == true);
        }
    }
    [[nodiscard]] rhi::RasterStatus settle(rhi::RasterStatus status)
    {
        constexpr usize ATTEMPTS = 100;
        for (usize attempt = 0; attempt < ATTEMPTS && status == rhi::RasterStatus::Pending; ++attempt)
        {
            for (usize request = 0; request < rhi::reference::PendingCount; ++request)
            {
                rhi::internal::RasterComplete(rhi::reference::PendingRequests[request], rhi::RasterStatus::Ready);
            }
            REQUIRE(rhi::PollLifetime(Graph.Device) == rhi::RasterStatus::Ready);
            status = Graph.Graph.Poll();
        }
        return status;
    }
};
} // namespace

TEST_CASE("Identified meshes are reused by revision and changed in a spare copy", "[render-graph][forward][resources]")
{
    IdentifiedMeshFixture fixture;
    REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
    // The drawn copy and its spare.
    CHECK(fixture.GetResources().CreatedMeshes == 2);
    CHECK(fixture.HasCurrentCopy() == true);

    // The same revision costs no comparison of bytes, whatever address holds it.
    ++fixture.Revisions.Geometry;
    REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
    CHECK(fixture.GetResources().ReusedMeshes == 1);
    CHECK(rhi::reference::BufferWrites == 0);

    // Each change writes one block of vertices and one of indices, and nothing is uploaded again.
    constexpr usize CHANGES = 6;
    for (usize change = 0; change < CHANGES; ++change)
    {
        const bool shouldAppend = change % 2 == 1;
        const usize written = rhi::reference::BufferWriteBytes;
        fixture.Change(shouldAppend);
        REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
        CHECK(fixture.HasCurrentCopy() == true);
        CHECK(fixture.GetResources().UpdatedMeshes == change + 1);
        CHECK(fixture.GetResources().CreatedMeshes == 2);
        // The spare is one revision behind, so it takes two changes.
        const usize blocks = 2 * (renderer::internal::VERTICES_PER_BLOCK * sizeof(renderer::internal::Vertex) +
                                  renderer::internal::INDICES_PER_BLOCK * sizeof(uint32));
        CHECK(rhi::reference::BufferWriteBytes - written <= blocks);
        fixture.Draw();
        rhi::reference::Completed = rhi::reference::Submitted;
    }

    // An owner that cannot list its changes gets a whole upload.
    fixture.Change();
    fixture.Content.BaseRevision = fixture.Content.Revision;
    REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
    CHECK(fixture.GetResources().CreatedMeshes == 3);
    CHECK(fixture.HasCurrentCopy() == true);
}

TEST_CASE("A mesh that outgrows its copies is uploaded whole with room to grow", "[render-graph][forward][resources]")
{
    IdentifiedMeshFixture fixture;
    REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
    const uint64 created = fixture.GetResources().CreatedMeshes;
    // Just past the room of a new copy, and within one upload of the reference backend.
    constexpr usize MORE_TRIANGLES = 515;
    for (usize triangle = 0; triangle < MORE_TRIANGLES; ++triangle)
    {
        fixture.Change(true);
    }
    REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
    CHECK(fixture.GetResources().CreatedMeshes == created + 1);
    CHECK(fixture.GetResources().UpdatedMeshes == 0);
    CHECK(fixture.HasCurrentCopy() == true);
}

TEST_CASE("Frames that the GPU still reads keep their copy of a changed mesh", "[render-graph][forward][resources]")
{
    IdentifiedMeshFixture fixture;
    REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
    // The GPU does not finish this frame until the test says so.
    fixture.Draw();
    fixture.Change();
    REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
    CHECK(fixture.GetResources().UpdatedMeshes == 1);
    CHECK(fixture.GetResources().CreatedMeshes == 2);
    // The frame reads one copy and the drawable scene holds the other, so the next change needs a third.
    const usize writes = rhi::reference::BufferWrites;
    fixture.Change();
    REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::BufferWrites == writes);
    CHECK(fixture.GetResources().CreatedMeshes == 3);
    CHECK(fixture.HasCurrentCopy() == true);
    // From here three copies are enough, also while the frame is unfinished.
    constexpr usize CHANGES = 3;
    for (usize change = 0; change < CHANGES; ++change)
    {
        fixture.Change();
        REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
        CHECK(fixture.GetResources().CreatedMeshes == 3);
        CHECK(fixture.GetResources().UpdatedMeshes == change + 2);
        CHECK(fixture.HasCurrentCopy() == true);
    }
    rhi::reference::Completed = rhi::reference::Submitted;
    fixture.Draw();
}

TEST_CASE("A failed change of an identified mesh keeps the drawable scene", "[render-graph][forward][resources]")
{
    IdentifiedMeshFixture fixture;
    REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
    fixture.Change();
    const uint64 drawable = fixture.Graph.Graph.GetDrawableSceneRevision();

    SECTION("a failed write is replaced by a whole upload")
    {
        rhi::reference::BufferWriteStatus = rhi::RasterStatus::OutOfMemory;
        REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
        CHECK(fixture.GetResources().UpdatedMeshes == 0);
        CHECK(fixture.GetResources().CreatedMeshes == 3);
        CHECK(fixture.HasCurrentCopy() == true);
    }
    SECTION("a backend that cannot write buffers uploads whole meshes")
    {
        rhi::reference::BufferWriteStatus = rhi::RasterStatus::Unsupported;
        REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
        CHECK(fixture.GetResources().CreatedMeshes == 3);
        CHECK(fixture.HasCurrentCopy() == true);
    }
    SECTION("without a write or an upload the last scene stays drawable")
    {
        rhi::reference::BufferWriteStatus = rhi::RasterStatus::OutOfMemory;
        rhi::reference::Next = rhi::RasterStatus::Failed;
        CHECK(fixture.Update() == rhi::RasterStatus::Failed);
        CHECK(fixture.Graph.Graph.GetDrawableSceneRevision() == drawable);
        rhi::reference::BufferWriteStatus = rhi::RasterStatus::Ready;
        rhi::reference::Next = rhi::RasterStatus::Ready;
        fixture.Draw();
        // The next change lists the refused one as well.
        fixture.Change();
        REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
        CHECK(fixture.HasCurrentCopy() == true);
        rhi::reference::Completed = rhi::reference::Submitted;
        fixture.Draw();
    }
    SECTION("an invalid vertex is refused before any write")
    {
        fixture.Positions[0].Y = std::numeric_limits<float32>::infinity();
        CHECK(fixture.Update() == rhi::RasterStatus::InvalidDescription);
        CHECK(fixture.Graph.Graph.GetDrawableSceneRevision() == drawable);
        CHECK(rhi::reference::BufferWrites == 0);
        fixture.Positions[0].Y = 0;
        fixture.Change();
        REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
        CHECK(fixture.HasCurrentCopy() == true);
    }
    SECTION("counts without their storage are refused before any read")
    {
        const bool hasIndices = GENERATE(false, true);
        fixture.HasIndexStorage = hasIndices;
        fixture.HasPositionStorage = hasIndices == false;
        CHECK(fixture.Update() == rhi::RasterStatus::InvalidDescription);
        CHECK(fixture.Graph.Graph.GetDrawableSceneRevision() == drawable);
        CHECK(rhi::reference::BufferWrites == 0);
        fixture.HasIndexStorage = true;
        fixture.HasPositionStorage = true;
        ++fixture.Revisions.Geometry;
        REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
        CHECK(fixture.HasCurrentCopy() == true);
    }
    SECTION("an index outside the mesh is refused")
    {
        fixture.Indices[0] = static_cast<uint32>(fixture.Positions.GetSize());
        CHECK(fixture.Update() == rhi::RasterStatus::InvalidDescription);
        CHECK(fixture.Graph.Graph.GetDrawableSceneRevision() == drawable);
        CHECK(rhi::reference::BufferWrites == 0);
    }
}

TEST_CASE("A geometry change keeps the materials whose inputs are equal", "[render-graph][forward][resources]")
{
    IdentifiedMeshFixture fixture;
    renderer::DirectLight light;
    light.SourceId = 1;
    light.Color = {1, 1, 1};
    light.Direction = {0, 0, -1};
    light.Intensity = 1;
    fixture.Inputs.Lights = {&light, 1};
    REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
    CHECK(fixture.GetResources().CreatedMaterials == 1);
    CHECK(fixture.GetResources().ReusedMaterials == 0);
    const auto moveInside = [&fixture]() {
        fixture.Change();
        fixture.Positions[0].X = 0;
        fixture.Positions[0].Y += 0.01F;
    };
    moveInside();
    REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
    CHECK(fixture.GetResources().CreatedMaterials == 1);
    CHECK(fixture.GetResources().ReusedMaterials == 1);

    SECTION("a frame in flight and later scenes share one material")
    {
        // The GPU does not finish this frame until the test says so.
        fixture.Draw();
        constexpr usize CHANGES = 4;
        for (usize change = 0; change < CHANGES; ++change)
        {
            moveInside();
            REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
            CHECK(fixture.HasCurrentCopy() == true);
        }
        CHECK(fixture.GetResources().CreatedMaterials == 1);
        CHECK(fixture.GetResources().ReusedMaterials == CHANGES + 1);
        // Replacing the material leaves the submitted frame its own.
        fixture.Material.Emission = {0, 1, 0};
        ++fixture.Revisions.Materials;
        REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
        CHECK(fixture.GetResources().CreatedMaterials == 2);
        rhi::reference::Completed = rhi::reference::Submitted;
        fixture.Draw();
    }
    SECTION("a changed material is created again")
    {
        fixture.Material.Emission = {0, 1, 0};
        ++fixture.Revisions.Materials;
        moveInside();
        REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
        CHECK(fixture.GetResources().CreatedMaterials == 2);
        CHECK(fixture.GetResources().ReusedMaterials == 1);
    }
    SECTION("a changed light creates the materials again")
    {
        light.Intensity = 2;
        ++fixture.Revisions.Lights;
        moveInside();
        REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
        CHECK(fixture.GetResources().CreatedMaterials == 2);
        CHECK(fixture.GetResources().ReusedMaterials == 1);
    }
    SECTION("a caller without revisions gets new materials")
    {
        fixture.Revisions = {};
        REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
        CHECK(fixture.GetResources().CreatedMaterials == 2);
        // The scene that it replaces had no revisions either.
        fixture.Revisions = {1, 1, 1, 1, 1};
        REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
        CHECK(fixture.GetResources().CreatedMaterials == 3);
        CHECK(fixture.GetResources().ReusedMaterials == 1);
    }
    SECTION("a failed replacement leaves the drawable scene its material")
    {
        const uint64 drawable = fixture.Graph.Graph.GetDrawableSceneRevision();
        fixture.Material.Emission = {0, 1, 0};
        ++fixture.Revisions.Materials;
        rhi::reference::Next = rhi::RasterStatus::Failed;
        CHECK(fixture.Update() == rhi::RasterStatus::Failed);
        rhi::reference::Next = rhi::RasterStatus::Ready;
        CHECK(fixture.Graph.Graph.GetDrawableSceneRevision() == drawable);
        fixture.Draw();
        rhi::reference::Completed = rhi::reference::Submitted;
        CHECK(fixture.GetResources().CreatedMaterials == 1);
        // The next scene compares with the drawable one, so the earlier values find its material again.
        fixture.Material.Emission = {1, 0, 0};
        ++fixture.Revisions.Materials;
        REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
        CHECK(fixture.GetResources().CreatedMaterials == 1);
        CHECK(fixture.GetResources().ReusedMaterials == 2);
        fixture.Draw();
    }
}

TEST_CASE("Meshes without an identity are still compared by their bytes", "[render-graph][forward][resources]")
{
    IdentifiedMeshFixture fixture;
    fixture.Content = {};
    REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
    CHECK(fixture.GetResources().CreatedMeshes == 1);
    ++fixture.Revisions.Geometry;
    REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
    CHECK(fixture.GetResources().ReusedMeshes == 1);
    fixture.Positions[0].X += 0.01F;
    ++fixture.Revisions.Geometry;
    REQUIRE(fixture.Update() == rhi::RasterStatus::Ready);
    CHECK(fixture.GetResources().CreatedMeshes == 2);
    CHECK(fixture.GetResources().UpdatedMeshes == 0);
    CHECK(rhi::reference::BufferWrites == 0);
    CHECK(fixture.HasCurrentCopy() == true);
}

TEST_CASE("spatial graph passes retain resize and camera transactions without scene coverage",
          "[render-graph][bilinear]")
{
    const format::Technique technique = GENERATE(format::Technique::BilinearUpscale,
                                                 format::Technique::MetalFxSpatialUpscale,
                                                 format::Technique::MetalFxSpatialPerceptualUpscale);
    GraphFixture fixture;
    rhi::reference::IsSpatialUpscaleAvailable = true;
    constexpr usize UPSCALE_RESOURCE_COUNT = 3;
    constexpr usize UPSCALE_PASS_COUNT = 2;
    StaticArray<format::Resource, UPSCALE_RESOURCE_COUNT> resources{
        {fixture.Resources[0], fixture.Resources[1], {192, 128, format::Aspect::Color, 2, 0, 1}}};
    resources[0].IsExported = 0;
    for (usize index = 0; index < RESOURCE_COUNT; ++index)
    {
        resources[index].ViewNumerator = 1;
        resources[index].ViewDenominator = 2;
    }
    resources[2].ViewNumerator = 1;
    resources[2].ViewDenominator = 1;
    StaticArray<format::Pass, UPSCALE_PASS_COUNT> passes{{fixture.Passes[0],
                                                          {technique,
                                                           0,
                                                           2,
                                                           format::ABSENT,
                                                           format::Load::Clear,
                                                           format::Store::Store,
                                                           format::Load::Discard,
                                                           format::Store::Discard,
                                                           0}}};
    passes[1].SceneData = 0;
    passes[1].SourceColor = 0;
    fixture.Targets[0].Target = 2;
    renderer::RenderGraphPlan plan = fixture.MakePlan();
    plan.Description.ResourceCount = UPSCALE_RESOURCE_COUNT;
    plan.Description.PassCount = UPSCALE_PASS_COUNT;
    plan.Resources = {resources.GetData(), resources.GetSize()};
    plan.Passes = {passes.GetData(), passes.GetSize()};
    REQUIRE(fixture.Graph.Initialize(fixture.Device, plan, fixture.MakePrograms(), nullptr, 192, 128) ==
            rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    CHECK(report.Covered == 2);
    const usize shaders = rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)];
    const usize pipelines = rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Pipeline)];
    rhi::SubmissionToken completion;
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Draws == (technique == format::Technique::BilinearUpscale ? 2 : 1));
    CHECK(rhi::reference::SpatialUpscaleEncodes == (technique == format::Technique::BilinearUpscale ? 0 : 1));
    rhi::reference::Completed = rhi::reference::Submitted;
    rhi::TextureHandle oldOutput;
    rhi::TextureAspect aspect;
    REQUIRE(fixture.Graph.GetExport(2, oldOutput, aspect) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Graph.Resize(193, 129) == rhi::RasterStatus::Pending);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 1);
    REQUIRE(fixture.Graph.GetExport(2, oldOutput, aspect) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    format::Resource description{};
    REQUIRE(fixture.Graph.GetResourceDescription(0, description) == true);
    CHECK(description.Width == 97);
    CHECK(description.Height == 65);
    REQUIRE(fixture.Graph.GetResourceDescription(2, description) == true);
    CHECK(description.Width == 193);
    CHECK(description.Height == 129);
    fixture.Cameras[0].WorldToClip.Columns[3].X = .1F;
    REQUIRE(fixture.Update(report, renderer::RenderGraphCoveragePolicy::RejectIncomplete, 2) ==
            rhi::RasterStatus::Ready);
    completion = {};
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)] == shaders);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Pipeline)] == pipelines);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::SpatialUpscaler)] ==
          (technique == format::Technique::BilinearUpscale ? 0 : 2));
    rhi::reference::Completed = rhi::reference::Submitted;
    REQUIRE(fixture.Graph.Resize(257, 193) == rhi::RasterStatus::Pending);
    rhi::reference::Next = rhi::RasterStatus::Pending;
    REQUIRE(fixture.Update(report, renderer::RenderGraphCoveragePolicy::RejectIncomplete, 3) ==
            rhi::RasterStatus::Pending);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 2);
    completion = {};
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    rhi::reference::Completed = rhi::reference::Submitted;
    rhi::reference::Next = rhi::RasterStatus::Ready;
    for (usize request = 0; request < rhi::reference::PendingCount; ++request)
    {
        rhi::internal::RasterComplete(rhi::reference::PendingRequests[request], rhi::RasterStatus::Failed);
    }
    REQUIRE(fixture.Graph.Poll() == rhi::RasterStatus::Failed);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 2);
    REQUIRE(fixture.Graph.GetResourceDescription(2, description) == true);
    CHECK(description.Width == 193);
    completion = {};
    REQUIRE(fixture.Graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
}

namespace
{
constexpr usize BILINEAR_RESOURCE_COUNT = 3;
constexpr usize BILINEAR_PASS_COUNT = 2;
constexpr uint32 BILINEAR_REFERENCE_WIDTH = 192;
constexpr uint32 BILINEAR_REFERENCE_HEIGHT = 128;
/// A ColorAndDepth pass at half the reference extent upscaled bilinearly into an exported RGBA8 target or the
/// surface. The plan borrows this object's records.
struct BilinearGraphPlan final
{
    StaticArray<format::Resource, BILINEAR_RESOURCE_COUNT> Resources{};
    StaticArray<format::Pass, BILINEAR_PASS_COUNT> Passes{};
    StaticArray<format::Camera, CAMERA_COUNT> Targets{{{2}}};
    BilinearGraphPlan(const GraphFixture& fixture, bool isSurface)
    {
        Resources = {{fixture.Resources[0],
                      fixture.Resources[1],
                      {BILINEAR_REFERENCE_WIDTH,
                       BILINEAR_REFERENCE_HEIGHT,
                       format::Aspect::Color,
                       2,
                       isSurface == true ? 1U : 0U,
                       isSurface == true ? 0U : 1U}}};
        Resources[0].IsExported = 0;
        for (usize index = 0; index < RESOURCE_COUNT; ++index)
        {
            Resources[index].ViewNumerator = 1;
            Resources[index].ViewDenominator = 2;
        }
        Resources[2].ViewNumerator = 1;
        Resources[2].ViewDenominator = 1;
        Passes = {{fixture.Passes[0],
                   {format::Technique::BilinearUpscale,
                    0,
                    2,
                    format::ABSENT,
                    format::Load::Clear,
                    format::Store::Store,
                    format::Load::Discard,
                    format::Store::Discard,
                    0}}};
        Passes[1].SceneData = 0;
        Passes[1].SourceColor = 0;
    }
    [[nodiscard]] renderer::RenderGraphPlan Make(const GraphFixture& fixture) const noexcept
    {
        renderer::RenderGraphPlan plan = fixture.MakePlan();
        plan.Description.ResourceCount = BILINEAR_RESOURCE_COUNT;
        plan.Description.PassCount = BILINEAR_PASS_COUNT;
        plan.Resources = {Resources.GetData(), Resources.GetSize()};
        plan.Passes = {Passes.GetData(), Passes.GetSize()};
        plan.Cameras = {Targets.GetData(), Targets.GetSize()};
        return plan;
    }
};
[[nodiscard]] rhi::RasterStatus InitializeBilinearGraph(GraphFixture& inoutFixture,
                                                        renderer::RenderGraph& inoutGraph,
                                                        const BilinearGraphPlan& plan,
                                                        renderer::RenderGraphProgramCache* cacheOrNull)
{
    return inoutGraph.Initialize(inoutFixture.Device,
                                 plan.Make(inoutFixture),
                                 inoutFixture.MakePrograms(),
                                 nullptr,
                                 BILINEAR_REFERENCE_WIDTH,
                                 BILINEAR_REFERENCE_HEIGHT,
                                 nullptr,
                                 cacheOrNull);
}
[[nodiscard]] rhi::RasterStatus
UpdateGraph(GraphFixture& inoutFixture, renderer::RenderGraph& inoutGraph, uint64 revision)
{
    renderer::RenderGraphReport report;
    return inoutGraph.Update({inoutFixture.Meshes.GetData(), inoutFixture.Meshes.GetSize()},
                             {inoutFixture.Items.GetData(), inoutFixture.Items.GetSize()},
                             {inoutFixture.Cameras.GetData(), inoutFixture.Cameras.GetSize()},
                             revision,
                             renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                             report);
}
[[nodiscard]] usize CountPipelineCreations() noexcept
{
    return rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Pipeline)];
}
[[nodiscard]] usize CountShaderCreations() noexcept
{
    return rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)];
}
[[nodiscard]] renderer::RenderGraphPipelineReport GetPipelineReport(const renderer::RenderGraph& graph)
{
    renderer::RenderGraphPipelineReport report;
    REQUIRE(graph.GetPipelineReport(report) == rhi::RasterStatus::Ready);
    return report;
}
} // namespace

TEST_CASE("bilinear intermediate reuse waits for the submission containing its last sampler",
          "[render-graph][bilinear][pool]")
{
    GraphFixture fixture;
    const BilinearGraphPlan plan{fixture, false};
    renderer::RenderGraphAttachmentPool pool;
    REQUIRE(pool.Initialize(fixture.Device) == rhi::RasterStatus::Ready);
    const auto initialize = [&](renderer::RenderGraph& outGraph) {
        return outGraph.Initialize(fixture.Device,
                                   plan.Make(fixture),
                                   fixture.MakePrograms(),
                                   &pool,
                                   BILINEAR_REFERENCE_WIDTH,
                                   BILINEAR_REFERENCE_HEIGHT);
    };
    renderer::RenderGraph first;
    REQUIRE(initialize(first) == rhi::RasterStatus::Ready);
    REQUIRE(UpdateGraph(fixture, first, 1) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completed;
    REQUIRE(first.Render(fixture.Surface, BILINEAR_REFERENCE_WIDTH, BILINEAR_REFERENCE_HEIGHT, completed) ==
            rhi::RasterStatus::Ready);
    rhi::reference::Completed = rhi::reference::Submitted;
    rhi::TextureHandle intermediate;
    rhi::TextureAspect aspect{};
    REQUIRE(first.GetResourceAllocation(plan.Passes[1].SourceColor, intermediate, aspect) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken pending;
    REQUIRE(first.Render(fixture.Surface, BILINEAR_REFERENCE_WIDTH, BILINEAR_REFERENCE_HEIGHT, pending) ==
            rhi::RasterStatus::Ready);
    rhi::RasterTextureState sampled;
    REQUIRE(rhi::GetTextureState(fixture.Device, intermediate, sampled) == rhi::RasterStatus::Ready);
    CHECK((sampled.Use == rhi::RasterTextureUse::SampledFragment || sampled.Use == rhi::RasterTextureUse::SampledBoth));
    REQUIRE(rhi::GetStatus(fixture.Device, sampled.Dependency) == rhi::RasterStatus::Pending);
    first.Reset();
    REQUIRE(pool.GetReport().IdleAllocations == 1);

    renderer::RenderGraph replacement;
    REQUIRE(initialize(replacement) == rhi::RasterStatus::Ready);
    CHECK(replacement.GetAllocationReport().CreatedAllocations == 2);
    CHECK(replacement.GetAllocationReport().ReusedAllocations == 0);
    REQUIRE(pool.GetReport().DeferredAcquisitions == 1);
    rhi::reference::Completed = rhi::reference::Submitted;
    REQUIRE(rhi::GetStatus(fixture.Device, pending) == rhi::RasterStatus::Ready);
    // Keep the replacement live. The only idle backing belongs to the first graph.
    renderer::RenderGraph later;
    REQUIRE(initialize(later) == rhi::RasterStatus::Ready);
    CHECK(later.GetAllocationReport().CreatedAllocations == 1);
    CHECK(later.GetAllocationReport().ReusedAllocations == 1);
    REQUIRE(UpdateGraph(fixture, later, 2) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken last;
    REQUIRE(later.Render(fixture.Surface, BILINEAR_REFERENCE_WIDTH, BILINEAR_REFERENCE_HEIGHT, last) ==
            rhi::RasterStatus::Ready);
    rhi::reference::Completed = rhi::reference::Submitted;
    rhi::TextureHandle rebound;
    REQUIRE(later.GetResourceAllocation(plan.Passes[1].SourceColor, rebound, aspect) == rhi::RasterStatus::Ready);
    CHECK(rebound == intermediate);
}

TEST_CASE("bilinear graphs sharing a program cache prepare one upscale pipeline per target",
          "[render-graph][bilinear][managed-pipeline]")
{
    GraphFixture fixture;
    renderer::RenderGraphProgramCache cache;
    REQUIRE(cache.Initialize(fixture.Device) == rhi::RasterStatus::Ready);
    const BilinearGraphPlan offscreen{fixture, false};
    const BilinearGraphPlan surface{fixture, true};
    renderer::RenderGraph active;
    REQUIRE(InitializeBilinearGraph(fixture, active, offscreen, &cache) == rhi::RasterStatus::Ready);
    REQUIRE(UpdateGraph(fixture, active, 1) == rhi::RasterStatus::Ready);
    renderer::RenderGraphPipelineReport report = GetPipelineReport(active);
    CHECK(report.Upscale.Requests == 1);
    CHECK(report.Upscale.SharedRequests == 0);
    CHECK(report.Upscale.ReadyRequests == 1);
    CHECK(cache.GetReport().CreatedEntries == 1);
    CHECK(cache.GetReport().Leases == 1);
    const usize shaders = CountShaderCreations();
    const usize pipelines = CountPipelineCreations();
    const uint64 sharedRequests = report.Device.SharedRequests;

    // A second compatible instance, like a candidate generation beside the active one, joins both the
    // dependency set and the native pipeline: only its own scene-stage pipelines are created.
    renderer::RenderGraph candidate;
    REQUIRE(InitializeBilinearGraph(fixture, candidate, offscreen, &cache) == rhi::RasterStatus::Ready);
    const usize sceneShaders = CountShaderCreations() - shaders;
    const usize scenePipelines = CountPipelineCreations() - pipelines;
    REQUIRE(UpdateGraph(fixture, candidate, 1) == rhi::RasterStatus::Ready);
    report = GetPipelineReport(candidate);
    CHECK(report.Upscale.Requests == 1);
    CHECK(report.Upscale.SharedRequests == 1);
    CHECK(report.Upscale.ReadyRequests == 1);
    CHECK(report.Device.SharedRequests == sharedRequests + 1);
    CHECK(CountShaderCreations() - shaders == sceneShaders);
    CHECK(CountPipelineCreations() - pipelines == scenePipelines);
    CHECK(cache.GetReport().CreatedEntries == 1);
    CHECK(cache.GetReport().SharedLeases == 1);
    CHECK(cache.GetReport().LiveEntries == 1);
    CHECK(cache.GetReport().Leases == 2);

    // An incompatible target contract (the surface rather than RGBA8) receives its own pipeline from the
    // same shared shaders and layout.
    renderer::RenderGraph presenting;
    const usize beforeSurface = CountPipelineCreations();
    REQUIRE(InitializeBilinearGraph(fixture, presenting, surface, &cache) == rhi::RasterStatus::Ready);
    const usize surfaceScenePipelines = CountPipelineCreations() - beforeSurface;
    REQUIRE(UpdateGraph(fixture, presenting, 1) == rhi::RasterStatus::Ready);
    report = GetPipelineReport(presenting);
    CHECK(report.Upscale.Requests == 1);
    CHECK(report.Upscale.SharedRequests == 0);
    CHECK(CountPipelineCreations() - beforeSurface == surfaceScenePipelines + 1);
    CHECK(cache.GetReport().CreatedEntries == 1);
    CHECK(cache.GetReport().Leases == 3);

    // Releasing the active instance keeps the candidate's shared pipeline and dependencies drawable.
    active.Reset();
    CHECK(cache.GetReport().Leases == 2);
    rhi::SubmissionToken completion;
    REQUIRE(candidate.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Draws == 2);
    candidate.Reset();
    presenting.Reset();
    CHECK(cache.GetReport().Leases == 0);
    CHECK(cache.GetReport().LiveEntries == 0);
    CHECK(cache.GetReport().ReleasedEntries == 1);
}

TEST_CASE("bilinear graphs without a shared cache keep private upscale dependencies",
          "[render-graph][bilinear][managed-pipeline]")
{
    GraphFixture fixture;
    const BilinearGraphPlan offscreen{fixture, false};
    renderer::RenderGraph first;
    REQUIRE(InitializeBilinearGraph(fixture, first, offscreen, nullptr) == rhi::RasterStatus::Ready);
    REQUIRE(UpdateGraph(fixture, first, 1) == rhi::RasterStatus::Ready);
    renderer::RenderGraph second;
    REQUIRE(InitializeBilinearGraph(fixture, second, offscreen, nullptr) == rhi::RasterStatus::Ready);
    REQUIRE(UpdateGraph(fixture, second, 1) == rhi::RasterStatus::Ready);
    // Distinct shader incarnations never share a native pipeline.
    CHECK(GetPipelineReport(second).Upscale.SharedRequests == 0);
    // A cache bound to no device, or never initialized, is rejected before any GPU work.
    renderer::RenderGraphProgramCache unbound;
    renderer::RenderGraph rejected;
    const usize shaders = CountShaderCreations();
    CHECK(InitializeBilinearGraph(fixture, rejected, offscreen, &unbound) == rhi::RasterStatus::InvalidDescription);
    CHECK(CountShaderCreations() == shaders);
}

TEST_CASE("bilinear resize and input rebinding reuse the prepared upscale pipeline",
          "[render-graph][bilinear][managed-pipeline]")
{
    GraphFixture fixture;
    renderer::RenderGraphProgramCache cache;
    REQUIRE(cache.Initialize(fixture.Device) == rhi::RasterStatus::Ready);
    const BilinearGraphPlan offscreen{fixture, false};
    renderer::RenderGraph graph;
    REQUIRE(InitializeBilinearGraph(fixture, graph, offscreen, &cache) == rhi::RasterStatus::Ready);
    REQUIRE(UpdateGraph(fixture, graph, 1) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    rhi::reference::Completed = rhi::reference::Submitted;
    const usize pipelines = CountPipelineCreations();
    const usize shaders = CountShaderCreations();
    const uint64 requests = GetPipelineReport(graph).Device.SharedRequests;
    // An extent-only resize replaces the source attachment, so the pass rebinds its input; a full
    // extraction rebinds it again. Neither requests a pipeline nor leases another dependency set.
    REQUIRE(graph.Resize(BILINEAR_REFERENCE_WIDTH + 1, BILINEAR_REFERENCE_HEIGHT + 1) == rhi::RasterStatus::Pending);
    REQUIRE(UpdateGraph(fixture, graph, 2) == rhi::RasterStatus::Ready);
    fixture.Items[0].Material.Color = {.5F, .5F, .5F, 1};
    REQUIRE(UpdateGraph(fixture, graph, 3) == rhi::RasterStatus::Ready);
    completion = {};
    REQUIRE(graph.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    const renderer::RenderGraphPipelineReport report = GetPipelineReport(graph);
    CHECK(report.Upscale.Requests == 1);
    CHECK(report.Device.SharedRequests == requests);
    CHECK(CountPipelineCreations() == pipelines);
    CHECK(CountShaderCreations() == shaders);
    CHECK(cache.GetReport().CreatedEntries == 1);
    CHECK(cache.GetReport().Leases == 1);
}

TEST_CASE("a cancelled bilinear candidate releases its pending pipeline request",
          "[render-graph][bilinear][managed-pipeline]")
{
    GraphFixture fixture;
    renderer::RenderGraphProgramCache cache;
    REQUIRE(cache.Initialize(fixture.Device) == rhi::RasterStatus::Ready);
    const BilinearGraphPlan offscreen{fixture, false};
    const BilinearGraphPlan surface{fixture, true};
    renderer::RenderGraph active;
    REQUIRE(InitializeBilinearGraph(fixture, active, offscreen, &cache) == rhi::RasterStatus::Ready);
    REQUIRE(UpdateGraph(fixture, active, 1) == rhi::RasterStatus::Ready);
    rhi::PipelinePreparationReport device;
    REQUIRE(rhi::GetPipelinePreparationReport(fixture.Device, device) == rhi::RasterStatus::Ready);
    const uint32 preparing = device.PreparingPipelines;

    // The candidate draws to another target, so its upscale request queues its own native creation.
    renderer::RenderGraph candidate;
    REQUIRE(InitializeBilinearGraph(fixture, candidate, surface, &cache) == rhi::RasterStatus::Ready);
    rhi::reference::Next = rhi::RasterStatus::Pending;
    REQUIRE(UpdateGraph(fixture, candidate, 1) == rhi::RasterStatus::Pending);
    // Complete the candidate's asynchronous scene resources one poll at a time until its upscale program
    // queues its pipeline request; that native creation is then left pending.
    constexpr usize POLL_ATTEMPTS = 64;
    usize completed = 0;
    for (usize attempt = 0; attempt < POLL_ATTEMPTS && GetPipelineReport(candidate).Upscale.Requests == 0; ++attempt)
    {
        for (; completed < rhi::reference::PendingCount; ++completed)
        {
            rhi::internal::RasterComplete(rhi::reference::PendingRequests[completed], rhi::RasterStatus::Ready);
        }
        CHECK(candidate.Poll() == rhi::RasterStatus::Pending);
    }
    REQUIRE(GetPipelineReport(candidate).Upscale.Requests == 1);
    CHECK(GetPipelineReport(candidate).Upscale.ReadyRequests == 0);
    REQUIRE(rhi::GetPipelinePreparationReport(fixture.Device, device) == rhi::RasterStatus::Ready);
    CHECK(device.PreparingPipelines > preparing);

    // The active graph keeps drawing while the replacement is pending, then the candidate is cancelled.
    rhi::SubmissionToken completion;
    REQUIRE(active.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    candidate.Reset();
    rhi::reference::Next = rhi::RasterStatus::Ready;
    for (; completed < rhi::reference::PendingCount; ++completed)
    {
        rhi::internal::RasterComplete(rhi::reference::PendingRequests[completed], rhi::RasterStatus::Ready);
    }
    rhi::reference::Completed = rhi::reference::Submitted;
    REQUIRE(rhi::PollLifetime(fixture.Device) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::GetPipelinePreparationReport(fixture.Device, device) == rhi::RasterStatus::Ready);
    CHECK(device.PreparingPipelines == preparing);
    CHECK(cache.GetReport().Leases == 1);
    completion = {};
    REQUIRE(active.Render(fixture.Surface, 96, 64, completion) == rhi::RasterStatus::Ready);
    CHECK(GetPipelineReport(active).Upscale.ReadyRequests == 1);
}

TEST_CASE("an accepted bilinear frame retains its released upscale pipeline until completion",
          "[render-graph][bilinear][managed-pipeline]")
{
    GraphFixture fixture;
    renderer::RenderGraphProgramCache cache;
    REQUIRE(cache.Initialize(fixture.Device) == rhi::RasterStatus::Ready);
    const renderer::RenderGraphPrograms programs = fixture.MakePrograms();
    const StaticArray<uint8, TEXEL_BYTES> texel{{255, 128, 64, 255}};
    rhi::TextureDescription sourceDescription;
    sourceDescription.Width = 1;
    sourceDescription.Height = 1;
    rhi::TextureHandle source;
    REQUIRE(rhi::CreateTexture(fixture.Device,
                               sourceDescription,
                               {{texel.GetData(), texel.GetSize()}, TEXEL_BYTES},
                               source) == rhi::RasterStatus::Ready);
    renderer::internal::RenderGraphUpscaleProgram program;
    REQUIRE(program.Initialize(cache, programs.CompositeVertex, programs.CompositeFragment, true) ==
            rhi::RasterStatus::Ready);
    const usize pipelines = rhi::reference::Destroys[static_cast<usize>(rhi::internal::RasterKind::Pipeline)];
    const usize shaders = rhi::reference::Destroys[static_cast<usize>(rhi::internal::RasterKind::Shader)];
    {
        renderer::internal::RenderGraphUpscalePass pass;
        REQUIRE(pass.Initialize(program, source) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
        REQUIRE(pass.Draw({}) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
    }
    // The last request and lease are released while the accepted frame still references the pipeline.
    program.Reset();
    CHECK(program.HasRequest() == false);
    CHECK(cache.GetReport().Leases == 0);
    CHECK(cache.GetReport().ReleasedEntries == 1);
    REQUIRE(rhi::PollLifetime(fixture.Device) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Destroys[static_cast<usize>(rhi::internal::RasterKind::Pipeline)] == pipelines);
    CHECK(rhi::reference::Destroys[static_cast<usize>(rhi::internal::RasterKind::Shader)] == shaders);
    rhi::reference::Completed = rhi::reference::Submitted;
    REQUIRE(rhi::PollLifetime(fixture.Device) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Destroys[static_cast<usize>(rhi::internal::RasterKind::Pipeline)] == pipelines + 1);
    CHECK(rhi::reference::Destroys[static_cast<usize>(rhi::internal::RasterKind::Shader)] == shaders + 2);
    REQUIRE(rhi::Destroy(fixture.Device, source) == rhi::RasterStatus::Ready);
}

TEST_CASE("bilinear numeric plans reject aliasing and uninitialized reads before GPU creation",
          "[render-graph][bilinear]")
{
    const format::Technique technique = GENERATE(format::Technique::BilinearUpscale,
                                                 format::Technique::MetalFxSpatialUpscale,
                                                 format::Technique::MetalFxSpatialPerceptualUpscale);
    GraphFixture fixture;
    constexpr usize UPSCALE_RESOURCE_COUNT = 3;
    constexpr usize UPSCALE_PASS_COUNT = 2;
    StaticArray<format::Resource, UPSCALE_RESOURCE_COUNT> resources{
        {fixture.Resources[0], fixture.Resources[1], {192, 128, format::Aspect::Color, 2, 0, 1}}};
    resources[0].IsExported = 0;
    StaticArray<format::Pass, UPSCALE_PASS_COUNT> passes{{fixture.Passes[0],
                                                          {technique,
                                                           0,
                                                           2,
                                                           format::ABSENT,
                                                           format::Load::Clear,
                                                           format::Store::Store,
                                                           format::Load::Discard,
                                                           format::Store::Discard,
                                                           0}}};
    passes[1].SceneData = 0;
    passes[1].SourceColor = 2;
    fixture.Targets[0].Target = 2;
    renderer::RenderGraphPlan plan = fixture.MakePlan();
    plan.Description.ResourceCount = UPSCALE_RESOURCE_COUNT;
    plan.Description.PassCount = UPSCALE_PASS_COUNT;
    plan.Resources = {resources.GetData(), resources.GetSize()};
    plan.Passes = {passes.GetData(), passes.GetSize()};
    const usize shaders = rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)];
    CHECK(fixture.Graph.Initialize(fixture.Device, plan, fixture.MakePrograms()) ==
          rhi::RasterStatus::InvalidDescription);
    passes[1].SourceColor = 0;
    passes[0].ColorStore = format::Store::Discard;
    CHECK(fixture.Graph.Initialize(fixture.Device, plan, fixture.MakePrograms()) ==
          rhi::RasterStatus::InvalidDescription);
    if (technique != format::Technique::BilinearUpscale)
    {
        passes[0].ColorStore = format::Store::Store;
        CHECK(fixture.Graph.Initialize(fixture.Device, plan, fixture.MakePrograms()) == rhi::RasterStatus::Unsupported);
    }
    passes[0].ColorStore = format::Store::Store;
    passes[1].DenoisingQuality = static_cast<uint32>(format::ProcessingQuality::Balanced);
    CHECK(fixture.Graph.Initialize(fixture.Device, plan, fixture.MakePrograms()) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)] == shaders);
}

TEST_CASE("A capture's band count keeps each band's estimated GPU time under the dispatch target",
          "[render-graph][render-graph-tiles]")
{
    using ludus::foundation::uint32;
    using ludus::foundation::uint64;
    using ludus::graphics::renderer::ComputeRenderGraphCaptureTileCount;
    using ludus::graphics::renderer::MAX_RENDER_GRAPH_RAY_TILES;
    using ludus::graphics::renderer::RenderGraphRayWorkload;
    constexpr uint64 FULL_HD_PIXELS = uint64{1920} * 1080;
    // No work and a small image need no bands.
    CHECK(ComputeRenderGraphCaptureTileCount({}) == 1);
    CHECK(ComputeRenderGraphCaptureTileCount({ .Pixels = uint64{96} * 64, .Lights = 2 }) == 1);
    // 1920 x 1080 x (1 + 2 x 32) queries x 8 ns is about 1.08 s: five quarter-second bands.
    constexpr uint32 FULL_HD_LIGHTS = 32;
    constexpr uint32 FULL_HD_TILES = 5;
    CHECK(ComputeRenderGraphCaptureTileCount({ .Pixels = FULL_HD_PIXELS, .Lights = FULL_HD_LIGHTS }) == FULL_HD_TILES);
    // A kernel cannot exceed its linked budget, so lights beyond 128 cost no more.
    constexpr uint32 BUDGET_LIGHTS = 128;
    constexpr uint32 MANY_LIGHTS = 3200;
    CHECK(ComputeRenderGraphCaptureTileCount({ .Pixels = FULL_HD_PIXELS, .Lights = MANY_LIGHTS }) ==
          ComputeRenderGraphCaptureTileCount({ .Pixels = FULL_HD_PIXELS, .Lights = BUDGET_LIGHTS }));
    // Beyond MAX_RENDER_GRAPH_RAY_TILES bands the estimate saturates.
    constexpr uint64 HUGE_PIXELS = uint64{1} << 40U;
    CHECK(ComputeRenderGraphCaptureTileCount({ .Pixels = HUGE_PIXELS, .Lights = MANY_LIGHTS }) ==
          MAX_RENDER_GRAPH_RAY_TILES);
}

TEST_CASE("Every graph failure reason has a description for the author", "[render-graph][render-graph-failures]")
{
    using ludus::graphics::renderer::DescribeRenderGraphFailureReason;
    using ludus::graphics::renderer::MAX_RENDER_GRAPH_FAILURE_REASONS;
    using ludus::graphics::renderer::RENDER_GRAPH_FAILURE_AUTHORED_FIRST;
    using ludus::graphics::renderer::RenderGraphFailureReason;
    for (ludus::foundation::uint32 reason = 0; reason < MAX_RENDER_GRAPH_FAILURE_REASONS; ++reason)
    {
        CAPTURE(reason);
        CHECK(std::string_view(DescribeRenderGraphFailureReason(reason)).empty() == false);
    }
    CHECK(std::string_view(DescribeRenderGraphFailureReason(MAX_RENDER_GRAPH_FAILURE_REASONS)).empty() == true);
    // Every named reason has its own sentence, not the one for codes no enumerator names yet.
    constexpr ludus::foundation::uint32 LAST_NAMED =
        static_cast<ludus::foundation::uint32>(RenderGraphFailureReason::GeometryStatisticsCapacity);
    const std::string_view unnamed = DescribeRenderGraphFailureReason(LAST_NAMED + 1);
    for (ludus::foundation::uint32 reason = 0; reason <= LAST_NAMED; ++reason)
    {
        CAPTURE(reason);
        CHECK(std::string_view(DescribeRenderGraphFailureReason(reason)) != unnamed);
    }
    // The engine's reasons are distinct from the authored range's generic sentence.
    CHECK(std::string_view(DescribeRenderGraphFailureReason(
              static_cast<ludus::foundation::uint32>(RenderGraphFailureReason::VisibilityBudget))) !=
          std::string_view(DescribeRenderGraphFailureReason(RENDER_GRAPH_FAILURE_AUTHORED_FIRST)));
}

TEST_CASE("Render graph exposes stable persistent buffers without transferring ownership",
          "[render-graph][compute-workload]")
{
    GraphFixture fixture;
    constexpr uint32 STORAGE_BYTES = 64;
    constexpr usize EXTENDED_RESOURCES = RESOURCE_COUNT + 1;
    StaticArray<format::Resource, EXTENDED_RESOURCES> resources{};
    for (usize i = 0; i < RESOURCE_COUNT; ++i)
    {
        resources[i] = fixture.Resources[i];
    }
    resources[RESOURCE_COUNT] = {STORAGE_BYTES, 1, format::Aspect::Buffer, RESOURCE_COUNT, 0, 0};
    renderer::RenderGraphPlan plan = fixture.MakePlan();
    plan.Description.ResourceCount = EXTENDED_RESOURCES;
    plan.Resources = {resources.GetData(), resources.GetSize()};
    REQUIRE(fixture.Graph.Initialize(fixture.Device, plan, fixture.MakePrograms()) == rhi::RasterStatus::Ready);
    rhi::BufferHandle buffer;
    usize bytes = 0;
    REQUIRE(fixture.Graph.GetPersistentBuffer(RESOURCE_COUNT, buffer, bytes) == rhi::RasterStatus::Ready);
    CHECK(bytes == STORAGE_BYTES);
    CHECK(rhi::GetStatus(fixture.Device, buffer) == rhi::RasterStatus::Ready);
    const rhi::BufferHandle saved = buffer;
    CHECK(fixture.Graph.GetPersistentBuffer(0, buffer, bytes) == rhi::RasterStatus::Unsupported);
    CHECK(buffer == saved);
    CHECK(bytes == STORAGE_BYTES);
    CHECK(fixture.Graph.GetPersistentBuffer(EXTENDED_RESOURCES, buffer, bytes) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(buffer == saved);
    fixture.Graph.Reset();
    CHECK(rhi::GetStatus(fixture.Device, saved) == rhi::RasterStatus::InvalidHandle);
}
