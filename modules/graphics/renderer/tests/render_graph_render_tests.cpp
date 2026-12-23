// Portable RG2/RG3 pixel suite: cooked fixture graphs draw, export color and depth, carry bound
// uniforms and LUSL callbacks, and activate runtime generations with the pixels of their compiled
// headers. Each native backend cooks the fixtures for its own profile (SPIR-V, Metal or DXIL).

#include "baseline_renderer_composite.h"
#include "composite_recipe_fixture.h"
#include "render_graph_gpu_fixture.h"
#include "renderer_composite.h"
#include "renderer_composite_slots.h"
#include "rg2_bound.h"
#include "rg2_depth.h"
#include "rg2_depth_display.h"
#include "rg2_independent.h"
#include "rg2_masked_color.h"
#include "rg2_masked_depth.h"
#include "rg2_offscreen.h"
#include "rg2_surface.h"
#include "shared_lusl.h"
#include "shared_slang.h"

#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>

#include <cstdio>
#include <new>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::foundation;
using namespace ludus::graphics::renderer::testing;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace packages = ludus::render_graph_packages;
namespace shaders = ludus::shaders;
namespace format = ludus::content::render_graph_format;
namespace threading = ludus::foundation::threading;
namespace timing = ludus::foundation::time;
namespace
{
constexpr PackageLocation SURFACE_PACKAGE{LUDUS_RG3_SURFACE_DIRECTORY, "rg2_surface.lurgrt"};
constexpr PackageLocation BOUND_PACKAGE{LUDUS_RG3_BOUND_DIRECTORY, "rg2_bound.lurgrt"};
/// rg2_bound with its vertex, color and depth callbacks written in LUSL.
constexpr PackageLocation BOUND_LUSL_PACKAGE{LUDUS_RG3_BOUND_LUSL_DIRECTORY, "rg2_bound_lusl.lurgrt"};
constexpr PackageLocation BOUND_LUSL_VARIANT_PACKAGE{LUDUS_RG3_BOUND_LUSL_VARIANT_DIRECTORY,
                                                     "rg2_bound_lusl_variant.lurgrt"};
core::UniquePtr<renderer::RenderGraphPackage> LoadSurfacePackage()
{
    return LoadPackage(SURFACE_PACKAGE);
}
/// Compare one runtime stage description with the compiled header's, target by target.
void CheckSameStage(const rhi::RasterShaderDescription& runtime, const rhi::RasterShaderDescription& compiled)
{
    CHECK(runtime.Artifact.Stage == compiled.Artifact.Stage);
    REQUIRE(runtime.Artifact.Spirv.GetSize() == compiled.Artifact.Spirv.GetSize());
    for (usize word = 0; word < compiled.Artifact.Spirv.GetSize(); ++word)
    {
        REQUIRE(runtime.Artifact.Spirv[word] == compiled.Artifact.Spirv[word]);
    }
    CHECK(runtime.Artifact.SpirvEntry == compiled.Artifact.SpirvEntry);
    CHECK(runtime.Artifact.Msl == compiled.Artifact.Msl);
    CHECK(runtime.Artifact.MslEntry == compiled.Artifact.MslEntry);
    CHECK(runtime.Artifact.Wgsl == compiled.Artifact.Wgsl);
    CHECK(runtime.Artifact.WgslEntry == compiled.Artifact.WgslEntry);
    CHECK(runtime.Artifact.GlslEs == compiled.Artifact.GlslEs);
    CHECK(runtime.Artifact.GlslEsEntry == compiled.Artifact.GlslEsEntry);
    REQUIRE(runtime.Artifact.Dxil.GetSize() == compiled.Artifact.Dxil.GetSize());
    for (usize byte = 0; byte < compiled.Artifact.Dxil.GetSize(); ++byte)
    {
        REQUIRE(runtime.Artifact.Dxil[byte] == compiled.Artifact.Dxil[byte]);
    }
    CHECK(runtime.Artifact.DxilEntry == compiled.Artifact.DxilEntry);
    REQUIRE(runtime.Inputs.GetSize() == compiled.Inputs.GetSize());
    for (usize input = 0; input < compiled.Inputs.GetSize(); ++input)
    {
        CHECK(runtime.Inputs[input].Location == compiled.Inputs[input].Location);
        CHECK(runtime.Inputs[input].Format == compiled.Inputs[input].Format);
    }
    REQUIRE(runtime.Bindings.GetSize() == compiled.Bindings.GetSize());
    for (usize binding = 0; binding < compiled.Bindings.GetSize(); ++binding)
    {
        CHECK(runtime.Bindings[binding].Binding == compiled.Bindings[binding].Binding);
        CHECK(runtime.Bindings[binding].Kind == compiled.Bindings[binding].Kind);
        CHECK(runtime.Bindings[binding].Visibility == compiled.Bindings[binding].Visibility);
        CHECK(runtime.Bindings[binding].MinSize == compiled.Bindings[binding].MinSize);
    }
    for (usize slot = 0; slot < format::UNIFORM_SLOT_COUNT; ++slot)
    {
        CHECK(runtime.UniformBlocks[slot] == compiled.UniformBlocks[slot]);
    }
}
/// Compare every numeric uniform record of a decoded generation with its compiled header.
void CheckSameUniforms(const renderer::RenderGraphPlan& runtime, const renderer::RenderGraphPlan& compiled)
{
    CHECK(runtime.Description.UniformValueCount == compiled.Description.UniformValueCount);
    REQUIRE(runtime.UniformBindings.GetSize() == compiled.UniformBindings.GetSize());
    for (usize i = 0; i < compiled.UniformBindings.GetSize(); ++i)
    {
        CHECK(runtime.UniformBindings[i].Program == compiled.UniformBindings[i].Program);
        CHECK(runtime.UniformBindings[i].Slot == compiled.UniformBindings[i].Slot);
        CHECK(runtime.UniformBindings[i].Stages == compiled.UniformBindings[i].Stages);
        CHECK(runtime.UniformBindings[i].ValueOffset == compiled.UniformBindings[i].ValueOffset);
        CHECK(runtime.UniformBindings[i].ValueCount == compiled.UniformBindings[i].ValueCount);
    }
    REQUIRE(runtime.UniformBlocks.GetSize() == compiled.UniformBlocks.GetSize());
    for (usize i = 0; i < compiled.UniformBlocks.GetSize(); ++i)
    {
        CHECK(runtime.UniformBlocks[i].Binding == compiled.UniformBlocks[i].Binding);
        CHECK(runtime.UniformBlocks[i].Target == compiled.UniformBlocks[i].Target);
        CHECK(runtime.UniformBlocks[i].Size == compiled.UniformBlocks[i].Size);
    }
    REQUIRE(runtime.UniformFields.GetSize() == compiled.UniformFields.GetSize());
    for (usize i = 0; i < compiled.UniformFields.GetSize(); ++i)
    {
        CHECK(runtime.UniformFields[i].Binding == compiled.UniformFields[i].Binding);
        CHECK(runtime.UniformFields[i].Target == compiled.UniformFields[i].Target);
        CHECK(runtime.UniformFields[i].ValueOffset == compiled.UniformFields[i].ValueOffset);
        CHECK(runtime.UniformFields[i].Components == compiled.UniformFields[i].Components);
        CHECK(runtime.UniformFields[i].ByteOffset == compiled.UniformFields[i].ByteOffset);
    }
}
} // namespace
TEST_CASE("RG2 cooked graph renders extracted geometry and follows camera/instance changes", "[render-graph][gpu]")
{
    GraphGpuFixture fixture;
    REQUIRE(fixture.Graph.Initialize(fixture.Device,
                                     packages::rg2_surface::MakePlan(),
                                     packages::rg2_surface::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                         shaders::renderer_composite::Fragment())) ==
            rhi::RasterStatus::Ready);
    fixture.Update(1);
    fixture.Render();
    const usize centerPixel = (usize{32} * WIDTH + 48) * 4;
    CHECK(fixture.Pixels[centerPixel] == 255);
    CHECK(fixture.Pixels[centerPixel + 1] == 0);
    fixture.Items[0].MeshToWorld.Translation.X = 1;
    fixture.Update(2);
    fixture.Render();
    CHECK(fixture.Pixels[centerPixel] == 0);
    fixture.Cameras[0].WorldToClip.Columns[3].X = -1;
    fixture.Update(3);
    fixture.Render();
    CHECK(fixture.Pixels[centerPixel] == 255);
    CHECK(fixture.Graph.GetDrawableSceneRevision() == 3);
}
TEST_CASE("RG2 exported offscreen color matches the same direct raster graph", "[render-graph][gpu]")
{
    GraphGpuFixture* allocationOrNull = new (std::nothrow) GraphGpuFixture;
    const core::UniquePtr<GraphGpuFixture> fixtureStorage(allocationOrNull);
    REQUIRE(fixtureStorage.Get() != nullptr);
    GraphGpuFixture& fixture = *fixtureStorage;
    // Each RenderGraphPrograms is tens of KiB: build each package's programs once, in owned storage, so MSVC ASan's
    // instrumented frames, WARP's pipeline compilation and the 1 MiB Windows main-thread stack keep their margin.
    renderer::RenderGraphPrograms* surfaceAllocationOrNull = new (std::nothrow)
        renderer::RenderGraphPrograms(packages::rg2_surface::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                          shaders::renderer_composite::Fragment()));
    const core::UniquePtr<renderer::RenderGraphPrograms> surfacePrograms(surfaceAllocationOrNull);
    REQUIRE(surfacePrograms.Get() != nullptr);
    renderer::RenderGraphPrograms* offscreenAllocationOrNull = new (std::nothrow)
        renderer::RenderGraphPrograms(packages::rg2_offscreen::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                            shaders::renderer_composite::Fragment()));
    const core::UniquePtr<renderer::RenderGraphPrograms> offscreenPrograms(offscreenAllocationOrNull);
    REQUIRE(offscreenPrograms.Get() != nullptr);
    fixture.Items[0].Material.Color = {.25F, .5F, .75F, 1};
    REQUIRE(fixture.Graph.Initialize(fixture.Device, packages::rg2_surface::MakePlan(), *surfacePrograms) ==
            rhi::RasterStatus::Ready);
    fixture.Update(1);
    fixture.Render();
    Array<uint8> direct;
    REQUIRE(direct.TryAddRange({fixture.Pixels.GetData(), fixture.Pixels.GetSize()}) == true);
    fixture.Graph.Reset();
    REQUIRE(fixture.Graph.Initialize(fixture.Device, packages::rg2_offscreen::MakePlan(), *offscreenPrograms) ==
            rhi::RasterStatus::Ready);
    fixture.Update(2);
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    REQUIRE(fixture.Graph.GetExportAllocation(0, texture, aspect) == rhi::RasterStatus::Ready);
    REQUIRE(aspect == rhi::TextureAspect::Color);
    renderer::Renderer compositor;
    REQUIRE(compositor.Initialize(fixture.Device, offscreenPrograms->ColorVertex, offscreenPrograms->ColorFragment) ==
            rhi::RasterStatus::Ready);
    REQUIRE(compositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                       shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
    renderer::ViewMapping mapping;
    REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                         {0, 0, WIDTH, HEIGHT},
                                         WIDTH,
                                         HEIGHT,
                                         mapping) == rhi::RasterStatus::Ready);
    renderer::Presentation presentation;
    REQUIRE(compositor.PreparePresentation(texture, mapping, presentation) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
    REQUIRE(fixture.Graph.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
    REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
    const rhi::RasterStatus confirmed = fixture.Graph.ConfirmSubmission(completion);
    REQUIRE((confirmed == rhi::RasterStatus::Ready || confirmed == rhi::RasterStatus::Pending));
    REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
    for (usize i = 0; i < PIXEL_BYTES; ++i)
    {
        REQUIRE(fixture.Pixels[i] == direct[i]);
    }
}
TEST_CASE("RG2 depth-only export samples actual opaque geometry depth", "[render-graph][gpu]")
{
    GraphGpuFixture fixture;
    REQUIRE(fixture.Graph.Initialize(fixture.Device,
                                     packages::rg2_depth::MakePlan(),
                                     packages::rg2_depth::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                       shaders::renderer_composite::Fragment())) ==
            rhi::RasterStatus::Ready);
    fixture.Update(1);
    fixture.Render();
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    REQUIRE(fixture.Graph.GetExport(0, texture, aspect) == rhi::RasterStatus::Ready);
    REQUIRE(aspect == rhi::TextureAspect::Depth);
    rhi::TextureViewHandle depth;
    REQUIRE(rhi::CreateTextureView(fixture.Device, texture, { .Aspect = aspect }, depth) == rhi::RasterStatus::Ready);
    const rhi::RasterShaderDescription vertex = shaders::rg2_depth_display::Vertex();
    const rhi::RasterShaderDescription fragment = shaders::rg2_depth_display::Fragment();
    rhi::RasterShaderHandle vertexHandle;
    rhi::RasterShaderHandle fragmentHandle;
    REQUIRE(rhi::CreateRasterShader(fixture.Device, vertex, vertexHandle) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateRasterShader(fixture.Device, fragment, fragmentHandle) == rhi::RasterStatus::Ready);
    rhi::BindingLayoutHandle layout;
    REQUIRE(rhi::CreateBindingLayout(fixture.Device, fragment.Bindings, layout) == rhi::RasterStatus::Ready);
    const rhi::RasterBindingResource resource{ .Texture = depth };
    rhi::BindingSetHandle set;
    REQUIRE(rhi::CreateBindingSet(fixture.Device, layout, {&resource, 1}, set) == rhi::RasterStatus::Ready);
    const StaticArray<rhi::RasterVertexStream, STREAM_COUNT> streams{{{sizeof(math::Vector4), false}}};
    const StaticArray<rhi::RasterVertexAttribute, ATTRIBUTE_COUNT> attributes{
        {{0, 0, 0, rhi::RasterVertexFormat::Float4}}};
    rhi::RasterPipelineDescription description;
    description.Vertex = vertexHandle;
    description.Fragment = fragmentHandle;
    description.Layout = layout;
    description.Streams = {streams.GetData(), streams.GetSize()};
    description.Attributes = {attributes.GetData(), attributes.GetSize()};
    rhi::RasterPipelineHandle pipeline;
    REQUIRE(rhi::CreateRasterPipeline(fixture.Device, description, pipeline) == rhi::RasterStatus::Ready);
    const StaticArray<math::Vector4, VERTEX_COUNT> positions{{{-1, -1, 0, 1}, {3, -1, 0, 1}, {-1, 3, 0, 1}}};
    rhi::BufferHandle vertices;
    rhi::BufferHandle indices;
    REQUIRE(rhi::CreateBuffer(fixture.Device,
                              {rhi::BufferRole::Vertex, sizeof(positions)},
                              {reinterpret_cast<const uint8*>(positions.GetData()), sizeof(positions)},
                              vertices) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::CreateBuffer(fixture.Device,
                              {rhi::BufferRole::Index32, sizeof(fixture.Indices)},
                              {reinterpret_cast<const uint8*>(fixture.Indices.GetData()), sizeof(fixture.Indices)},
                              indices) == rhi::RasterStatus::Ready);
    const rhi::RasterVertexSlice slice{vertices, 0, sizeof(positions)};
    rhi::RasterDraw drawing;
    drawing.Pipeline = pipeline;
    drawing.Bindings = set;
    drawing.Vertices = {&slice, 1};
    drawing.Indices = indices;
    drawing.IndexCount = INDEX_COUNT;
    drawing.VertexCount = VERTEX_COUNT;
    const auto displayDepth = [&]() {
        REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
        REQUIRE(rhi::BeginRasterPass(fixture.Device, {}) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::DrawIndexed(fixture.Device, drawing) == rhi::RasterStatus::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
        REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
    };
    displayDepth();
    const usize centerPixel = (usize{32} * WIDTH + 48) * 4;
    CHECK(fixture.Pixels[centerPixel] >= 127);
    CHECK(fixture.Pixels[centerPixel] <= 128);
    CHECK(fixture.Pixels[0] == 255);
    fixture.Items[0].MeshToWorld.Translation.X = 1;
    fixture.Update(2);
    fixture.Render();
    displayDepth();
    CHECK(fixture.Pixels[centerPixel] == 255);
    fixture.Cameras[0].WorldToClip.Columns[3].X = -1;
    fixture.Update(3);
    fixture.Render();
    displayDepth();
    CHECK(fixture.Pixels[centerPixel] >= 127);
    CHECK(fixture.Pixels[centerPixel] <= 128);
}
TEST_CASE("RG3 cooked runtime generation decodes the compiled header's plan and stage artifacts",
          "[render-graph][activation]")
{
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadSurfacePackage();
    const BorrowedView<const uint8> identity = package->GetInterfaceIdentity();
    REQUIRE(identity.GetSize() == packages::rg2_surface::INTERFACE_IDENTITY.GetSize());
    for (usize i = 0; i < identity.GetSize(); ++i)
    {
        CHECK(identity[i] == packages::rg2_surface::INTERFACE_IDENTITY[i]);
    }
    const renderer::RenderGraphPlan runtimePlan = package->GetPlan();
    const renderer::RenderGraphPlan compiledPlan = packages::rg2_surface::MakePlan();
    CHECK(runtimePlan.Description.Version == compiledPlan.Description.Version);
    CHECK(runtimePlan.Description.CameraCount == compiledPlan.Description.CameraCount);
    REQUIRE(runtimePlan.Resources.GetSize() == compiledPlan.Resources.GetSize());
    for (usize i = 0; i < compiledPlan.Resources.GetSize(); ++i)
    {
        const format::Resource& runtime = runtimePlan.Resources[i];
        const format::Resource& compiled = compiledPlan.Resources[i];
        CHECK(runtime.Width == compiled.Width);
        CHECK(runtime.Height == compiled.Height);
        CHECK(runtime.Kind == compiled.Kind);
        CHECK(runtime.Backing == compiled.Backing);
        CHECK(runtime.IsSurface == compiled.IsSurface);
        CHECK(runtime.IsExported == compiled.IsExported);
    }
    REQUIRE(runtimePlan.Cameras.GetSize() == compiledPlan.Cameras.GetSize());
    for (usize i = 0; i < compiledPlan.Cameras.GetSize(); ++i)
    {
        CHECK(runtimePlan.Cameras[i].Target == compiledPlan.Cameras[i].Target);
    }
    REQUIRE(runtimePlan.Passes.GetSize() == compiledPlan.Passes.GetSize());
    for (usize i = 0; i < compiledPlan.Passes.GetSize(); ++i)
    {
        const format::Pass& runtime = runtimePlan.Passes[i];
        const format::Pass& compiled = compiledPlan.Passes[i];
        CHECK(runtime.Program == compiled.Program);
        CHECK(runtime.Camera == compiled.Camera);
        CHECK(runtime.Color == compiled.Color);
        CHECK(runtime.Depth == compiled.Depth);
        CHECK(runtime.ColorLoad == compiled.ColorLoad);
        CHECK(runtime.ColorStore == compiled.ColorStore);
        CHECK(runtime.DepthLoad == compiled.DepthLoad);
        CHECK(runtime.DepthStore == compiled.DepthStore);
        CHECK(runtime.AllowsRepeatedCoverage == compiled.AllowsRepeatedCoverage);
    }
    const renderer::RenderGraphPrograms runtime = package->GetPrograms({}, {});
    const renderer::RenderGraphPrograms compiled = packages::rg2_surface::MakePrograms({}, {});
    CheckSameStage(runtime.ColorVertex, compiled.ColorVertex);
    CheckSameStage(runtime.ColorFragment, compiled.ColorFragment);
    CheckSameStage(runtime.DepthVertex, compiled.DepthVertex);
    CheckSameStage(runtime.DepthFragment, compiled.DepthFragment);
    // The fixture is cooked for this host's native target and, outside Windows, WGSL; none may be
    // silently absent. Windows cooks the dxil profile alone, as its runtime packages do.
#if defined(LUDUS_TEST_METAL)
    CHECK(runtime.ColorVertex.Artifact.Msl.empty() == false);
    CHECK(runtime.ColorFragment.Artifact.Msl.empty() == false);
#elif defined(LUDUS_TEST_DXIL)
    CHECK(runtime.ColorVertex.Artifact.Dxil.IsEmpty() == false);
    CHECK(runtime.ColorFragment.Artifact.Dxil.IsEmpty() == false);
#else
    CHECK(runtime.ColorVertex.Artifact.Spirv.IsEmpty() == false);
    CHECK(runtime.ColorFragment.Artifact.Spirv.IsEmpty() == false);
#endif
#if !defined(LUDUS_TEST_DXIL)
    CHECK(runtime.ColorVertex.Artifact.Wgsl.empty() == false);
    CHECK(runtime.ColorFragment.Artifact.Wgsl.empty() == false);
#endif
}
TEST_CASE("RG3 runtime generation renders the same pixels as its compiled header across activation",
          "[render-graph][gpu][activation]")
{
    GraphGpuFixture fixture;
    fixture.Items[0].Material.Color = {.25F, .5F, .75F, 1};
    REQUIRE(fixture.Graph.Initialize(fixture.Device,
                                     packages::rg2_surface::MakePlan(),
                                     packages::rg2_surface::MakePrograms(shaders::renderer_composite::Vertex(),
                                                                         shaders::renderer_composite::Fragment())) ==
            rhi::RasterStatus::Ready);
    fixture.Update(1);
    fixture.Render();
    const StaticArray<uint8, PIXEL_BYTES> compiled = fixture.Pixels;
    fixture.Graph.Reset();
    renderer::RenderGraphActivation activation;
    REQUIRE(activation.Initialize(fixture.Device,
                                  {packages::rg2_surface::INTERFACE_IDENTITY.GetData(),
                                   packages::rg2_surface::INTERFACE_IDENTITY.GetSize()},
                                  shaders::renderer_composite::Vertex(),
                                  shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
    const rhi::RasterStatus staged = activation.Stage(LoadSurfacePackage());
    REQUIRE((staged == rhi::RasterStatus::Ready || staged == rhi::RasterStatus::Pending));
    rhi::RasterStatus polled = activation.Poll();
    for (usize attempt = 0; polled == rhi::RasterStatus::Pending && attempt < 1000; ++attempt)
    {
        threading::SleepFor(timing::Milliseconds(1));
        polled = activation.Poll();
    }
    REQUIRE(polled == rhi::RasterStatus::Ready);
    REQUIRE(activation.GetReport().ActiveGeneration == 1);
    // Stage a second decoded generation, then activate it at a frame boundary.
    renderer::RenderGraphReport report;
    REQUIRE(activation.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                              {fixture.Items.GetData(), fixture.Items.GetSize()},
                              {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                              1,
                              renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                              report) == rhi::RasterStatus::Ready);
    const rhi::RasterStatus restaged = activation.Stage(LoadSurfacePackage());
    REQUIRE((restaged == rhi::RasterStatus::Ready || restaged == rhi::RasterStatus::Pending));
    for (usize attempt = 0; activation.GetReport().ActiveGeneration != 2 && attempt < 1000; ++attempt)
    {
        threading::SleepFor(timing::Milliseconds(1));
        REQUIRE(activation.Poll() == rhi::RasterStatus::Ready);
        if (activation.GetReport().Candidate == renderer::RenderGraphCandidateState::NeedsUpdate)
        {
            REQUIRE(activation.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                      {fixture.Items.GetData(), fixture.Items.GetSize()},
                                      {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                      1,
                                      renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                      report) == rhi::RasterStatus::Ready);
        }
    }
    REQUIRE(activation.GetReport().ActiveGeneration == 2);
    renderer::RenderGraph* activeOrNull = activation.GetActiveOrNull();
    REQUIRE(activeOrNull != nullptr);
    rhi::SubmissionToken completion;
    REQUIRE(activeOrNull->Render(fixture.Surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
    for (usize i = 0; i < PIXEL_BYTES; ++i)
    {
        REQUIRE(fixture.Pixels[i] == compiled[i]);
    }
    activation.Reset();
}
namespace
{
constexpr usize BOUND_ITEM_COUNT = 2;
constexpr usize BOUND_VALUE_COUNT = packages::rg2_bound::UNIFORM_VALUE_COUNT;
constexpr usize MASK_VALUE_COUNT = packages::rg2_masked_depth::UNIFORM_VALUE_COUNT;
/// Two items left and right of center, each with its own per-draw Material values.
struct BoundScene final
{
    StaticArray<renderer::RenderGraphItem, BOUND_ITEM_COUNT> Items{};
    StaticArray<StaticArray<float32, BOUND_VALUE_COUNT>, BOUND_ITEM_COUNT> Values{};
    explicit BoundScene(const renderer::RenderGraphItem& prototype)
    {
        for (usize i = 0; i < BOUND_ITEM_COUNT; ++i)
        {
            Items[i] = prototype;
            Items[i].SourceId = i + 1;
            Items[i].MeshToWorld.Translation.X = i == 0 ? -.5F : .5F;
            Items[i].Uniforms = {Values[i].GetData(), BOUND_VALUE_COUNT};
        }
        constexpr usize TINT = packages::rg2_bound::UNIFORM_VALUE_MATERIAL_TINT;
        constexpr usize GAIN = packages::rg2_bound::UNIFORM_VALUE_MATERIAL_GAIN;
        Values[0][TINT] = 1;
        Values[0][GAIN] = 1;
        Values[1][TINT + 1] = 1;
        Values[1][GAIN] = .5F;
    }
    rhi::RasterStatus Update(renderer::RenderGraph& inoutGraph, GraphGpuFixture& inoutFixture, uint64 revision)
    {
        renderer::RenderGraphReport report;
        return inoutGraph.Update({inoutFixture.Meshes.GetData(), inoutFixture.Meshes.GetSize()},
                                 {Items.GetData(), Items.GetSize()},
                                 {inoutFixture.Cameras.GetData(), inoutFixture.Cameras.GetSize()},
                                 revision,
                                 renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                 report);
    }
};
renderer::RenderGraphPrograms MakeBoundPrograms()
{
    return packages::rg2_bound::MakePrograms(shaders::renderer_composite::Vertex(),
                                             shaders::renderer_composite::Fragment());
}
/// Render the bound scene once with the cooked package at `location`, composited by the
/// `composite` stages.
void RenderBoundPackage(const PackageLocation& location,
                        const rhi::RasterShaderDescription& compositeVertex,
                        const rhi::RasterShaderDescription& compositeFragment,
                        StaticArray<uint8, PIXEL_BYTES>& outPixels)
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> package = LoadPackage(location);
    REQUIRE(fixture.Graph.Initialize(fixture.Device,
                                     package->GetPlan(),
                                     package->GetPrograms(compositeVertex, compositeFragment)) ==
            rhi::RasterStatus::Ready);
    BoundScene scene{fixture.Items[0]};
    REQUIRE(scene.Update(fixture.Graph, fixture, 1) == rhi::RasterStatus::Ready);
    fixture.Render();
    outPixels = fixture.Pixels;
}
} // namespace
TEST_CASE("RG2 bound uniforms render per-draw material values without shader permutations", "[render-graph][gpu]")
{
    GraphGpuFixture fixture;
    REQUIRE(fixture.Graph.Initialize(fixture.Device, packages::rg2_bound::MakePlan(), MakeBoundPrograms()) ==
            rhi::RasterStatus::Ready);
    BoundScene scene{fixture.Items[0]};
    REQUIRE(scene.Update(fixture.Graph, fixture, 1) == rhi::RasterStatus::Ready);
    fixture.Render();
    const usize left = GetPixel(24, 32);
    const usize right = GetPixel(72, 32);
    CHECK(fixture.Pixels[left] == 255);
    CHECK(fixture.Pixels[left + 1] == 0);
    CHECK(fixture.Pixels[right] == 0);
    CHECK(fixture.Pixels[right + 1] >= 127);
    CHECK(fixture.Pixels[right + 1] <= 128);
    // Changing only runtime values republishes the extraction with the same cooked programs.
    scene.Values[0][packages::rg2_bound::UNIFORM_VALUE_MATERIAL_GAIN] = .5F;
    REQUIRE(scene.Update(fixture.Graph, fixture, 2) == rhi::RasterStatus::Ready);
    fixture.Render();
    CHECK(fixture.Pixels[left] >= 127);
    CHECK(fixture.Pixels[left] <= 128);
    CHECK(fixture.Pixels[right + 1] >= 127);
}
TEST_CASE("RG2 bound uniforms name the technique and items beyond the distinct-set limit", "[render-graph][gpu]")
{
    GraphGpuFixture fixture;
    REQUIRE(fixture.Graph.Initialize(fixture.Device, packages::rg2_bound::MakePlan(), MakeBoundPrograms()) ==
            rhi::RasterStatus::Ready);
    BoundScene drawable{fixture.Items[0]};
    REQUIRE(drawable.Update(fixture.Graph, fixture, 1) == rhi::RasterStatus::Ready);
    fixture.Render();
    const StaticArray<uint8, PIXEL_BYTES> shown = fixture.Pixels;
    // Items 0..15 fill the limit, 16 and 18 need further sets and 17 repeats item 0's values.
    constexpr usize LIMIT = format::MAX_UNIFORM_SETS;
    constexpr usize ITEM_COUNT = LIMIT + 3;
    constexpr usize REPEATED_ITEM = LIMIT + 1;
    constexpr float32 GAIN_STEP = 1.0F / 32;
    constexpr usize GAIN = packages::rg2_bound::UNIFORM_VALUE_MATERIAL_GAIN;
    StaticArray<renderer::RenderGraphItem, ITEM_COUNT> items{};
    StaticArray<StaticArray<float32, BOUND_VALUE_COUNT>, ITEM_COUNT> values{};
    for (usize i = 0; i < ITEM_COUNT; ++i)
    {
        values[i][GAIN] = i == REPEATED_ITEM ? values[0][GAIN] : static_cast<float32>(i + 1) * GAIN_STEP;
        items[i] = fixture.Items[0];
        items[i].SourceId = i + 1;
        items[i].Uniforms = {values[i].GetData(), BOUND_VALUE_COUNT};
    }
    const auto update = [&](usize count, uint64 revision, renderer::RenderGraphReport& outReport) {
        return fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                    {items.GetData(), count},
                                    {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                    revision,
                                    renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                    outReport);
    };
    renderer::RenderGraphReport report;
    CHECK(update(ITEM_COUNT, 2, report) == rhi::RasterStatus::CapacityExceeded);
    CHECK(fixture.Graph.GetLastRejection() == renderer::RenderGraphSceneRejection::UniformSets);
    CHECK(report.UniformSetExcessItems == 2);
    CHECK(report.UniformSetSourceId == LIMIT + 1);
    CHECK(format::GetTechniqueFamily(report.UniformSetTechnique) == format::Technique::ColorAndDepth);
    CHECK(fixture.Graph.GetReport().UniformSetExcessItems == 2);
    // The rejected extraction leaves the previously accepted scene drawable.
    fixture.Render();
    CHECK(fixture.Pixels == shown);
    // Exactly the limit prepares and clears the diagnosis.
    CHECK(update(LIMIT, 3, report) == rhi::RasterStatus::Ready);
    CHECK(fixture.Graph.GetLastRejection() == renderer::RenderGraphSceneRejection::None);
    CHECK(report.UniformSetExcessItems == 0);
    CHECK(report.UniformSetSourceId == 0);
}
TEST_CASE("Equivalent LUSL and Slang raster callbacks render the same pixels", "[render-graph][gpu]")
{
    // rg2_bound_lusl is rg2_bound with its vertex, color and depth callbacks ported to LUSL; they
    // read the schemas and material binding through graph_schemas.luslh. The manifest selects
    // the color callback's LUDUS_USE_MATERIAL_TINT branch to match the original Slang shader.
    StaticArray<uint8, PIXEL_BYTES> slang{};
    StaticArray<uint8, PIXEL_BYTES> lusl{};
    StaticArray<uint8, PIXEL_BYTES> variant{};
    RenderBoundPackage(BOUND_PACKAGE,
                       shaders::renderer_composite::Vertex(),
                       shaders::renderer_composite::Fragment(),
                       slang);
    RenderBoundPackage(BOUND_LUSL_PACKAGE,
                       shaders::renderer_composite::Vertex(),
                       shaders::renderer_composite::Fragment(),
                       lusl);
    RenderBoundPackage(BOUND_LUSL_VARIANT_PACKAGE,
                       shaders::renderer_composite::Vertex(),
                       shaders::renderer_composite::Fragment(),
                       variant);
    usize differingSlangBytes = 0;
    usize differingVariantBytes = 0;
    for (usize i = 0; i < PIXEL_BYTES; ++i)
    {
        differingSlangBytes += slang[i] != lusl[i] ? 1 : 0;
        differingVariantBytes += lusl[i] != variant[i] ? 1 : 0;
    }
    CHECK(differingSlangBytes == 0);
    CHECK(differingVariantBytes == 0);
    // The two draws carry different material values, so equality is not vacuous.
    const usize left = GetPixel(24, 32);
    const usize right = GetPixel(72, 32);
    CHECK(lusl[left] == 255);
    CHECK(lusl[right + 1] >= 127);
    CHECK(lusl[right + 1] <= 128);
}
TEST_CASE("The LUSL composite recipe binds its generated slots and renders the Slang original's pixels",
          "[render-graph][gpu][lusl]")
{
    // renderer_composite.lusl declares the texture and sampler without slots; the LUSL compiler
    // numbers them in declaration order and reports the table that renderer_composite_slots.h
    // spells (docs/architecture/shading-language.md#resources-and-bindings). The renderer binds
    // the same constants, generated from the same recipe source.
    namespace slots = shaders::renderer_composite::slots;
    const rhi::RasterShaderDescription vertex = shaders::renderer_composite::Vertex();
    const rhi::RasterShaderDescription fragment = shaders::renderer_composite::Fragment();
    REQUIRE(vertex.Inputs.GetSize() == 1);
    CHECK(vertex.Inputs[0].Location == shaders::renderer_composite::locations::INPUT_POSITION_UV);
    CHECK(vertex.Bindings.IsEmpty() == true);
    REQUIRE(fragment.Bindings.GetSize() == 2);
    CHECK(fragment.Bindings[0].Binding == slots::IMAGE);
    CHECK(fragment.Bindings[0].Kind == rhi::RasterBindingKind::Texture2D);
    CHECK(fragment.Bindings[1].Binding == slots::IMAGE_SAMPLER);
    CHECK(fragment.Bindings[1].Kind == rhi::RasterBindingKind::Sampler);
    // The Slang original (shaders/renderer_composite.slang) reflects the same table.
    const rhi::RasterShaderDescription baseline = shaders::baseline_renderer_composite::Fragment();
    REQUIRE(baseline.Bindings.GetSize() == fragment.Bindings.GetSize());
    for (usize i = 0; i < baseline.Bindings.GetSize(); ++i)
    {
        CHECK(baseline.Bindings[i].Binding == fragment.Bindings[i].Binding);
        CHECK(baseline.Bindings[i].Kind == fragment.Bindings[i].Kind);
    }
    // The graph's presentation composites through the renderer with each program.
    StaticArray<uint8, PIXEL_BYTES> slang{};
    StaticArray<uint8, PIXEL_BYTES> lusl{};
    RenderBoundPackage(BOUND_PACKAGE,
                       shaders::baseline_renderer_composite::Vertex(),
                       shaders::baseline_renderer_composite::Fragment(),
                       slang);
    RenderBoundPackage(BOUND_PACKAGE, vertex, fragment, lusl);
    usize differing = 0;
    for (usize i = 0; i < PIXEL_BYTES; ++i)
    {
        differing += slang[i] != lusl[i] ? 1 : 0;
    }
    CHECK(differing == 0);
    CHECK(lusl[GetPixel(24, 32)] == 255);
}
TEST_CASE("The composite recipe fixture shows the authored crop through the generated slots",
          "[render-graph][gpu][lusl]")
{
    // Issue 1736's verification fixture (tests/sdk_consumer/composite_recipe_fixture.h), which the
    // installed SDK consumer composite_recipe.cpp also runs: an asymmetric texture through the
    // composite stages with a cropped quad and a nearest sampler, against pixels derived from the
    // fixture inputs. The Slang original must produce the same bytes, and a linear
    // sampler, standing for a wrong sampler binding, must change pixels next to each texel edge.
    namespace fixture = ludus::qa::composite_recipe;
    GraphGpuFixture gpu;
    fixture::Pixels expected{};
    fixture::ComputeExpectedPixels(expected);
    const fixture::CompositeStages lusl
    {
        .Vertex = shaders::renderer_composite::Vertex(),
        .Fragment = shaders::renderer_composite::Fragment(),
        .ImageSlot = shaders::renderer_composite::slots::IMAGE,
        .SamplerSlot = shaders::renderer_composite::slots::IMAGE_SAMPLER,
        .PositionUvLocation = shaders::renderer_composite::locations::INPUT_POSITION_UV,
    };
    fixture::CompositeStages slang = lusl;
    slang.Vertex = shaders::baseline_renderer_composite::Vertex();
    slang.Fragment = shaders::baseline_renderer_composite::Fragment();
    const auto render = [&gpu](const fixture::CompositeStages& stages,
                               rhi::RasterFilter filter,
                               fixture::Pixels& outPixels) {
        const char* failure = "";
        const bool isRendered = fixture::RenderComposite(gpu.Device, gpu.Surface, stages, filter, outPixels, failure);
        INFO("Composite fixture step failed: " << failure);
        REQUIRE(isRendered == true);
    };
    fixture::Pixels luslPixels{};
    fixture::Pixels slangPixels{};
    fixture::Pixels linearPixels{};
    render(lusl, rhi::RasterFilter::Nearest, luslPixels);
    render(slang, rhi::RasterFilter::Nearest, slangPixels);
    render(lusl, rhi::RasterFilter::Linear, linearPixels);
    // The installed consumer prints the same line; equal hashes record that both runs drew this image.
    std::printf("COMPOSITE_RECIPE_FIXTURE,source-tree,%016llx\n",
                static_cast<unsigned long long>(fixture::HashPixels(luslPixels)));
    CHECK(fixture::CountDifferingPixels(luslPixels, expected) == 0);
    CHECK(fixture::CountDifferingPixels(slangPixels, luslPixels) == 0);
    fixture::CompositeStages game = lusl;
    fixture::Pixels gamePixels{};
    game.Vertex = shaders::shared_lusl::Vertex();
    game.Fragment = shaders::shared_lusl::Fragment();
    render(game, rhi::RasterFilter::Nearest, gamePixels);
    CHECK(fixture::CountDifferingPixels(gamePixels, expected) == 0);
    game.Vertex = shaders::shared_slang::Vertex();
    game.Fragment = shaders::shared_slang::Fragment();
    render(game, rhi::RasterFilter::Nearest, gamePixels);
    CHECK(fixture::CountDifferingPixels(gamePixels, expected) == 0);
    // Every covered pixel next to an inner texel edge blends with its neighbour under linear filtering.
    CHECK(fixture::CountDifferingPixels(linearPixels, expected) > 0);
    const usize edge =
        fixture::GetPixelOffset(fixture::CROP_BEGIN + fixture::PIXELS_PER_TEXEL_X - 1, fixture::CROP_BEGIN);
    CHECK(linearPixels[edge] != expected[edge]);
}
TEST_CASE("RG3 bound runtime generation carries the compiled uniform tables and renders the same pixels",
          "[render-graph][gpu][activation]")
{
    GraphGpuFixture fixture;
    const core::UniquePtr<renderer::RenderGraphPackage> decoded = LoadPackage(BOUND_PACKAGE);
    const BorrowedView<const uint8> identity = decoded->GetInterfaceIdentity();
    REQUIRE(identity.GetSize() == packages::rg2_bound::INTERFACE_IDENTITY.GetSize());
    for (usize i = 0; i < identity.GetSize(); ++i)
    {
        CHECK(identity[i] == packages::rg2_bound::INTERFACE_IDENTITY[i]);
    }
    CheckSameUniforms(decoded->GetPlan(), packages::rg2_bound::MakePlan());
    const renderer::RenderGraphPrograms runtime = decoded->GetPrograms({}, {});
    const renderer::RenderGraphPrograms compiled = packages::rg2_bound::MakePrograms({}, {});
    CheckSameStage(runtime.ColorVertex, compiled.ColorVertex);
    CheckSameStage(runtime.ColorFragment, compiled.ColorFragment);
    CHECK(runtime.ColorFragment.Bindings.IsEmpty() == false);
    REQUIRE(fixture.Graph.Initialize(fixture.Device, packages::rg2_bound::MakePlan(), MakeBoundPrograms()) ==
            rhi::RasterStatus::Ready);
    BoundScene scene{fixture.Items[0]};
    REQUIRE(scene.Update(fixture.Graph, fixture, 1) == rhi::RasterStatus::Ready);
    fixture.Render();
    const StaticArray<uint8, PIXEL_BYTES> header = fixture.Pixels;
    fixture.Graph.Reset();
    renderer::RenderGraphActivation activation;
    REQUIRE(activation.Initialize(
                fixture.Device,
                {packages::rg2_bound::INTERFACE_IDENTITY.GetData(), packages::rg2_bound::INTERFACE_IDENTITY.GetSize()},
                shaders::renderer_composite::Vertex(),
                shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
    const rhi::RasterStatus staged = activation.Stage(LoadPackage(BOUND_PACKAGE));
    REQUIRE((staged == rhi::RasterStatus::Ready || staged == rhi::RasterStatus::Pending));
    rhi::RasterStatus polled = activation.Poll();
    for (usize attempt = 0; polled == rhi::RasterStatus::Pending && attempt < 1000; ++attempt)
    {
        threading::SleepFor(timing::Milliseconds(1));
        polled = activation.Poll();
    }
    REQUIRE(polled == rhi::RasterStatus::Ready);
    renderer::RenderGraph* activeOrNull = activation.GetActiveOrNull();
    REQUIRE(activeOrNull != nullptr);
    REQUIRE(scene.Update(*activeOrNull, fixture, 1) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(activeOrNull->Render(fixture.Surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
    for (usize i = 0; i < PIXEL_BYTES; ++i)
    {
        REQUIRE(fixture.Pixels[i] == header[i]);
    }
    activation.Reset();
}
TEST_CASE("RG2 masked color and separately authored masked depth agree on authored coverage", "[render-graph][gpu]")
{
    GraphGpuFixture fixture;
    StaticArray<float32, MASK_VALUE_COUNT> mask{};
    mask[packages::rg2_masked_depth::UNIFORM_VALUE_MASK_THRESHOLD] = 0;
    fixture.Items[0].Coverage = renderer::RenderGraphMaterial::Masked;
    fixture.Items[0].Uniforms = {mask.GetData(), mask.GetSize()};
    DepthDisplay display{fixture.Device, shaders::rg2_depth_bits::Vertex(), shaders::rg2_depth_bits::Fragment()};
    // Masked depth-only export, the pre-Z technique's authored coverage.
    REQUIRE(fixture.Graph.Initialize(fixture.Device,
                                     packages::rg2_masked_depth::MakePlan(),
                                     packages::rg2_masked_depth::MakePrograms(
                                         shaders::renderer_composite::Vertex(),
                                         shaders::renderer_composite::Fragment())) == rhi::RasterStatus::Ready);
    fixture.Update(1);
    fixture.Render();
    rhi::TextureHandle texture;
    rhi::TextureAspect aspect;
    REQUIRE(fixture.Graph.GetExport(0, texture, aspect) == rhi::RasterStatus::Ready);
    REQUIRE(aspect == rhi::TextureAspect::Depth);
    StaticArray<uint8, PIXEL_BYTES> depthOnly{};
    display.Show(fixture.Surface, texture, depthOnly);
    // Mesh x >= threshold keeps the right half of the triangle at its 0.5 depth.
    constexpr usize PROBE_ROW = 32;
    constexpr usize KEPT_COLUMN = 55;
    constexpr usize DISCARDED_COLUMN = 40;
    CHECK(ReadDepthBits(depthOnly, KEPT_COLUMN, PROBE_ROW) == 0.5F);
    CHECK(ReadDepthBits(depthOnly, DISCARDED_COLUMN, PROBE_ROW) == 1.0F);
    CHECK(ReadDepthBits(depthOnly, 0, 0) == 1.0F);
    fixture.Graph.Reset();
    // Masked color technique, exporting its color and its depth aspect.
    REQUIRE(fixture.Graph.Initialize(fixture.Device,
                                     packages::rg2_masked_color::MakePlan(),
                                     packages::rg2_masked_color::MakePrograms(
                                         shaders::renderer_composite::Vertex(),
                                         shaders::renderer_composite::Fragment())) == rhi::RasterStatus::Ready);
    fixture.Update(2);
    fixture.Render();
    rhi::TextureHandle colorTexture;
    REQUIRE(fixture.Graph.GetExport(0, colorTexture, aspect) == rhi::RasterStatus::Ready);
    REQUIRE(aspect == rhi::TextureAspect::Color);
    REQUIRE(fixture.Graph.GetExport(1, texture, aspect) == rhi::RasterStatus::Ready);
    REQUIRE(aspect == rhi::TextureAspect::Depth);
    StaticArray<uint8, PIXEL_BYTES> colorDepth{};
    display.Show(fixture.Surface, texture, colorDepth);
    // Depth parity: the same authored coverage writes byte-identical depth in both techniques.
    for (usize i = 0; i < PIXEL_BYTES; ++i)
    {
        REQUIRE(colorDepth[i] == depthOnly[i]);
    }
    // Color parity: covered pixels are exactly those with geometry depth.
    renderer::Renderer compositor;
    const renderer::RenderGraphPrograms flat =
        packages::rg2_surface::MakePrograms(shaders::renderer_composite::Vertex(),
                                            shaders::renderer_composite::Fragment());
    REQUIRE(compositor.Initialize(fixture.Device, flat.ColorVertex, flat.ColorFragment) == rhi::RasterStatus::Ready);
    REQUIRE(compositor.InitializeViews(shaders::renderer_composite::Vertex(),
                                       shaders::renderer_composite::Fragment()) == rhi::RasterStatus::Ready);
    renderer::ViewMapping mapping;
    REQUIRE(renderer::ResolveViewMapping({WIDTH, HEIGHT, renderer::ScreenFit::Stretch},
                                         {0, 0, WIDTH, HEIGHT},
                                         WIDTH,
                                         HEIGHT,
                                         mapping) == rhi::RasterStatus::Ready);
    renderer::Presentation presentation;
    REQUIRE(compositor.PreparePresentation(colorTexture, mapping, presentation) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
    REQUIRE(compositor.DrawPresentation(presentation) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::backend::ReadHeadlessPixels(MakeSpan(fixture.Pixels)) == true);
    for (usize row = 0; row < HEIGHT; ++row)
    {
        for (usize column = 0; column < WIDTH; ++column)
        {
            const usize pixel = GetPixel(column, row);
            const bool hasGeometry = ReadDepthBits(depthOnly, column, row) != 1.0F;
            const bool isRed = fixture.Pixels[pixel] == 255 && fixture.Pixels[pixel + 1] == 0;
            REQUIRE(hasGeometry == isRed);
        }
    }
    static_cast<void>(compositor.Release(presentation));
    compositor.Reset();
    // Update only the per-draw threshold on the active graph.
    mask[packages::rg2_masked_depth::UNIFORM_VALUE_MASK_THRESHOLD] = 1;
    fixture.Update(3);
    fixture.Render();
    REQUIRE(fixture.Graph.GetExport(1, texture, aspect) == rhi::RasterStatus::Ready);
    display.Show(fixture.Surface, texture, colorDepth);
    CHECK(ReadDepthBits(colorDepth, KEPT_COLUMN, PROBE_ROW) == 1.0F);
}
TEST_CASE("RG2 masked techniques keep rejecting opaque and transparent items", "[render-graph][gpu]")
{
    GraphGpuFixture fixture;
    StaticArray<float32, MASK_VALUE_COUNT> mask{};
    fixture.Items[0].Uniforms = {mask.GetData(), mask.GetSize()};
    REQUIRE(fixture.Graph.Initialize(fixture.Device,
                                     packages::rg2_masked_depth::MakePlan(),
                                     packages::rg2_masked_depth::MakePrograms(
                                         shaders::renderer_composite::Vertex(),
                                         shaders::renderer_composite::Fragment())) == rhi::RasterStatus::Ready);
    for (const renderer::RenderGraphMaterial material :
         {renderer::RenderGraphMaterial::Opaque, renderer::RenderGraphMaterial::Transparent})
    {
        fixture.Items[0].Coverage = material;
        renderer::RenderGraphReport report;
        CHECK(fixture.Graph.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                   {fixture.Items.GetData(), fixture.Items.GetSize()},
                                   {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                   1,
                                   renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                   report) == rhi::RasterStatus::Unsupported);
        CHECK(report.Unsupported == 1);
    }
}

namespace
{
/// Recipe key the generated header carries for one technique on the device's target, or nullptr.
template <usize N>
const renderer::RenderGraphRecipeKey* FindRecipeKey(const StaticArray<renderer::RenderGraphRecipeKey, N>& keys,
                                                    format::Technique technique,
                                                    format::ShaderTarget target)
{
    for (const renderer::RenderGraphRecipeKey& key : keys)
    {
        if (key.Technique == technique && key.Target == target)
        {
            return &key;
        }
    }
    return nullptr;
}
/// The one used-technique row of a single-pass graph's pipeline report.
renderer::RenderGraphPipelineRecipe GetOnlyRecipe(const renderer::RenderGraph& graph,
                                                  renderer::RenderGraphPipelineReport& outReport)
{
    REQUIRE(graph.GetPipelineReport(outReport) == rhi::RasterStatus::Ready);
    REQUIRE(outReport.RecipeCount == 1);
    return outReport.Recipes[0];
}
} // namespace
TEST_CASE("RG2 masked recipes report device preparation; value edits and scene reuse create no pipeline",
          "[render-graph][gpu][pipeline-preparation]")
{
    struct Fixture final
    {
        renderer::RenderGraphPlan Plan;
        renderer::RenderGraphPrograms Programs;
        format::Technique Technique;
        const renderer::RenderGraphRecipeKey* (*FindKey)(format::Technique, format::ShaderTarget);
    };
    const Fixture fixtures[]{
        {packages::rg2_masked_color::MakePlan(),
         packages::rg2_masked_color::MakePrograms(shaders::renderer_composite::Vertex(),
                                                  shaders::renderer_composite::Fragment()),
         format::Technique::MaskedColorAndDepth,
         [](format::Technique technique, format::ShaderTarget target) {
             return FindRecipeKey(packages::rg2_masked_color::RECIPE_KEYS, technique, target);
         }},
        {packages::rg2_masked_depth::MakePlan(),
         packages::rg2_masked_depth::MakePrograms(shaders::renderer_composite::Vertex(),
                                                  shaders::renderer_composite::Fragment()),
         format::Technique::MaskedDepthOnly,
         [](format::Technique technique, format::ShaderTarget target) {
             return FindRecipeKey(packages::rg2_masked_depth::RECIPE_KEYS, technique, target);
         }},
    };
    for (const Fixture& cooked : fixtures)
    {
        GraphGpuFixture fixture;
        StaticArray<float32, MASK_VALUE_COUNT> mask{};
        fixture.Items[0].Coverage = renderer::RenderGraphMaterial::Masked;
        fixture.Items[0].Uniforms = {mask.GetData(), mask.GetSize()};
        REQUIRE(fixture.Graph.Initialize(fixture.Device, cooked.Plan, cooked.Programs) == rhi::RasterStatus::Ready);
        renderer::RenderGraphPipelineReport report;
        renderer::RenderGraphPipelineRecipe recipe = GetOnlyRecipe(fixture.Graph, report);
        // The row carries the build report's recipe key for this device's target.
        CHECK(recipe.Recipe.Technique == cooked.Technique);
        CHECK(recipe.Recipe.Target == report.Target);
        const renderer::RenderGraphRecipeKey* expectedOrNull = cooked.FindKey(cooked.Technique, report.Target);
        REQUIRE(expectedOrNull != nullptr);
        REQUIRE(recipe.HasRecipeKey == true);
        for (usize i = 0; i < format::IDENTITY_BYTES; ++i)
        {
            CHECK(recipe.Recipe.Key[i] == expectedOrNull->Key[i]);
        }
        // Prewarm completed every native pipeline before the first frame.
        CHECK(recipe.NativePipelines > 0);
        CHECK(recipe.ReadyPipelines == recipe.NativePipelines);
        CHECK(recipe.DrawnPipelines == 0);
        CHECK(recipe.FirstUseMisses == 0);
        CHECK(recipe.PrewarmSeconds > 0);
        CHECK(report.Device.HasDriverMemory == false);
        CHECK(report.Device.FirstUseMisses == 0);
        fixture.Update(1);
        fixture.Render();
        recipe = GetOnlyRecipe(fixture.Graph, report);
        CHECK(recipe.DrawnPipelines >= 1);
        const uint64 creations = report.Device.NativeCreations;
        const uint32 resident = report.Device.ResidentPipelines;
        const uint32 nativePipelines = recipe.NativePipelines;
        // A parameter-only edit: the per-draw Threshold is a uniform value, not a pipeline input.
        mask[packages::rg2_masked_depth::UNIFORM_VALUE_MASK_THRESHOLD] = 1;
        fixture.Update(2);
        fixture.Render();
        // A compatible scene replacement: moved geometry with the same coverage reuses the prepared pipelines.
        fixture.Items[0].MeshToWorld.Translation.X = .25F;
        fixture.Update(3);
        fixture.Render();
        recipe = GetOnlyRecipe(fixture.Graph, report);
        CHECK(report.Device.NativeCreations == creations);
        CHECK(report.Device.ResidentPipelines == resident);
        CHECK(recipe.NativePipelines == nativePipelines);
        CHECK(recipe.FirstUseMisses == 0);
        CHECK(report.Device.FirstUseMisses == 0);
        // A second graph with identical stages prepares its own native pipelines: stage pipelines are not shared.
        renderer::RenderGraph twin;
        REQUIRE(twin.Initialize(fixture.Device, cooked.Plan, cooked.Programs) == rhi::RasterStatus::Ready);
        renderer::RenderGraphPipelineReport twinReport;
        const renderer::RenderGraphPipelineRecipe twinRecipe = GetOnlyRecipe(twin, twinReport);
        CHECK(twinRecipe.NativePipelines == nativePipelines);
        CHECK(twinReport.Device.NativeCreations >= creations + nativePipelines);
        twin.Reset();
        fixture.Graph.Reset();
    }
}

TEST_CASE("independent entry points render different colors in one graph", "[render-graph][gpu][independent]")
{
    GraphGpuFixture fixture;
    core::UniquePtr<renderer::RenderGraphPackage> package;
    renderer::RenderGraphPlan plan = packages::rg2_independent::MakePlan();
    renderer::RenderGraphPrograms programs =
        packages::rg2_independent::MakePrograms(shaders::renderer_composite::Vertex(),
                                                shaders::renderer_composite::Fragment());
    SECTION("compiled header") {}
    SECTION("runtime package")
    {
        constexpr PackageLocation LOCATION{LUDUS_RG3_INDEPENDENT_DIRECTORY, "rg2_independent.lurgrt"};
        package = LoadPackage(LOCATION);
        plan = package->GetPlan();
        programs = package->GetPrograms(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
    }
    rhi::RasterStatus initialized = fixture.Graph.Initialize(fixture.Device, plan, programs);
    for (usize attempt = 0; attempt < 10000 && initialized == rhi::RasterStatus::Pending; ++attempt)
    {
        threading::SleepFor(timing::Milliseconds(1));
        initialized = fixture.Graph.Poll();
    }
    REQUIRE(initialized == rhi::RasterStatus::Ready);
    fixture.Update(1);
    fixture.Render();
    constexpr usize CHANNEL_COUNT = 4;
    constexpr usize SAMPLE_OFFSET_PIXEL = WIDTH / 16;
    constexpr usize LEFT = (HEIGHT / 2 * WIDTH + WIDTH / 2 - SAMPLE_OFFSET_PIXEL) * CHANNEL_COUNT;
    constexpr usize RIGHT = (HEIGHT / 2 * WIDTH + WIDTH / 2 + SAMPLE_OFFSET_PIXEL) * CHANNEL_COUNT;
    CHECK(fixture.Pixels[LEFT] > 0);
    CHECK(fixture.Pixels[LEFT + 1] == 0);
    CHECK(fixture.Pixels[RIGHT] == 0);
    CHECK(fixture.Pixels[RIGHT + 1] > 0);
}
