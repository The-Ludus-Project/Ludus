// RG3 runtime generations through the installed SDK, natively and in a browser.
// The installed ludus_compile_render_graph helper cooks offscreen graphs into
// compiled headers and `.lurgrt` runtime generations: the opaque static graph and
// the masked graph with per-draw uniforms, plus a native two-pass transparency graph. For each,
// this consumer renders the header's graph, then decodes the generation and
// activates it twice through RenderGraphActivation. Every exported RGBA8 byte of
// each activated generation must equal the compiled header's bytes; reading back
// the export avoids comparing browser canvas presentation instead of the graph's
// own output. The last native graph declares scene domains and then replays the
// World edits of scene_lifecycle.h, which the Editor's preview test runs as well.
#include "renderer_composite.h"
#include "rg3_masked.h"
#include "rg3_masked_package.h"
#include "rg3_runtime.h"
#include "rg3_runtime_package.h"

#include <ludus/foundation/base/config.h>
#if !defined(LUDUS_PLATFORM_WEB)
#    include "rg3_scene_domains.h"
#    include "rg3_scene_domains_package.h"
#    include "rg3_transparent.h"
#    include "rg3_transparent_package.h"
#    include "scene_lifecycle.h"
#    include <cstdio>
#endif
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>

#include <new>
#if defined(LUDUS_PLATFORM_WEB)
#    include <emscripten.h>
#    include <ludus/platform/base/window.h>
#endif
namespace
{
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace opaque = ludus::render_graph_packages::rg3_runtime;
namespace masked = ludus::render_graph_packages::rg3_masked;
namespace shaders = ludus::shaders;
constexpr uint32 WIDTH = 96;
constexpr uint32 HEIGHT = 64;
constexpr usize BYTES_PER_PIXEL = 4;
constexpr usize PIXEL_BYTES = usize{WIDTH} * HEIGHT * BYTES_PER_PIXEL;
/// All graphs export their color target as logical resource zero.
constexpr uint32 EXPORTED_COLOR = 0;
/// Activate the same generation twice: a first activation and a replacement at a frame boundary.
constexpr uint64 GENERATION_COUNT = 2;
constexpr usize VERTEX_COUNT = 3;
constexpr usize INDEX_COUNT = 3;
constexpr usize TABLE_COUNT = 1;
/// Byte offset of pixel (column, row) in the RGBA8 readback.
constexpr usize GetPixel(usize column, usize row) noexcept
{
    return (row * WIDTH + column) * BYTES_PER_PIXEL;
}
/// Center of the triangle; the comparison is over every byte, this only proves it is not empty.
constexpr usize CENTER_PIXEL = GetPixel(WIDTH / 2, HEIGHT / 2);
/// Masked graph probes at mid height: mesh x = +0.125 is covered, x = -0.125 is below the threshold.
constexpr usize KEPT_PIXEL = GetPixel(54, HEIGHT / 2);
constexpr usize DISCARDED_PIXEL = GetPixel(42, HEIGHT / 2);
/// Scene used to qualify a two-pass graph, or None for the original single-pass fixtures.
enum class Composite : uint8
{
    None,
    Panes,
    Blocked,
    LayerOverride,
    EqualDepth,
};
struct GraphFixture final
{
    renderer::RenderGraphPlan (*MakePlan)() noexcept = nullptr;
    renderer::RenderGraphPrograms (*MakePrograms)(const rhi::RasterShaderDescription&,
                                                  const rhi::RasterShaderDescription&) noexcept = nullptr;
    BorrowedView<const uint8> Identity;
    BorrowedView<const uint8> Package;
    BorrowedView<const renderer::RenderGraphRecipeKey> Recipes;
    bool IsMasked = false;
    Composite Scene = Composite::None;
    /// Run the World edits of scene_lifecycle.h after the last activation.
    bool HasLifecycle = false;
};
#if defined(LUDUS_PLATFORM_WEB)
constexpr usize FIXTURE_COUNT = 2;
#else
namespace panes = ludus::render_graph_packages::rg3_transparent;
namespace domains = ludus::render_graph_packages::rg3_scene_domains;
namespace lifecycle = ludus::sdk_consumer::scene_lifecycle;
constexpr usize FIXTURE_COUNT = 7;
GraphFixture MakeTransparentFixture(Composite scene) noexcept
{
    return {panes::MakePlan,
            panes::MakePrograms,
            {panes::INTERFACE_IDENTITY.GetData(), panes::INTERFACE_IDENTITY.GetSize()},
            {RG3_TRANSPARENT_PACKAGE.GetData(), RG3_TRANSPARENT_PACKAGE.GetSize()},
            {panes::RECIPE_KEYS.GetData(), panes::RECIPE_KEYS.GetSize()},
            false,
            scene};
}
#endif
const StaticArray<GraphFixture, FIXTURE_COUNT> FIXTURES{{
    {opaque::MakePlan,
     opaque::MakePrograms,
     {opaque::INTERFACE_IDENTITY.GetData(), opaque::INTERFACE_IDENTITY.GetSize()},
     {RG3_RUNTIME_PACKAGE.GetData(), RG3_RUNTIME_PACKAGE.GetSize()},
     {opaque::RECIPE_KEYS.GetData(), opaque::RECIPE_KEYS.GetSize()},
     false},
    {masked::MakePlan,
     masked::MakePrograms,
     {masked::INTERFACE_IDENTITY.GetData(), masked::INTERFACE_IDENTITY.GetSize()},
     {RG3_MASKED_PACKAGE.GetData(), RG3_MASKED_PACKAGE.GetSize()},
     {masked::RECIPE_KEYS.GetData(), masked::RECIPE_KEYS.GetSize()},
     true},
#if !defined(LUDUS_PLATFORM_WEB)
    MakeTransparentFixture(Composite::Panes),
    MakeTransparentFixture(Composite::Blocked),
    MakeTransparentFixture(Composite::LayerOverride),
    MakeTransparentFixture(Composite::EqualDepth),
    {domains::MakePlan,
     domains::MakePrograms,
     {domains::INTERFACE_IDENTITY.GetData(), domains::INTERFACE_IDENTITY.GetSize()},
     {RG3_SCENE_DOMAINS_PACKAGE.GetData(), RG3_SCENE_DOMAINS_PACKAGE.GetSize()},
     {domains::RECIPE_KEYS.GetData(), domains::RECIPE_KEYS.GetSize()},
     false,
     Composite::Panes,
     true},
#endif
}};
/// Per-draw Mask values for the masked graph: cover mesh x >= 0.
StaticArray<float32, masked::UNIFORM_VALUE_COUNT> gMask{};
/// Steps of the qualification, in order.
enum class Step : uint8
{
    StartCompiled,
    PrepareCompiled,
    CaptureCompiled,
    StartActivation,
    Activate,
    CaptureActivated,
    UpdateLifecycle,
    CaptureLifecycle,
};
/// Sub-steps of rendering one frame and reading its export back.
enum class Capture : uint8
{
    Render,
    AwaitExport,
    AwaitReadback,
};
rhi::DeviceHandle gDevice;
rhi::SurfaceHandle gSurface;
renderer::RenderGraph gCompiled;
renderer::RenderGraphActivation gActivation;
StaticArray<math::Vector3, VERTEX_COUNT> gPositions{{{-.5F, -.5F, .5F}, {.5F, -.5F, .5F}, {0, .5F, .5F}}};
StaticArray<uint32, INDEX_COUNT> gIndices{{0, 1, 2}};
StaticArray<renderer::RenderGraphMesh, TABLE_COUNT> gMeshes{};
constexpr usize COMPOSITE_ITEMS = 3;
StaticArray<renderer::RenderGraphItem, COMPOSITE_ITEMS> gItems{};
StaticArray<renderer::ViewDescription, TABLE_COUNT> gCameras{};
StaticArray<uint8, PIXEL_BYTES> gExpected{};
StaticArray<uint8, PIXEL_BYTES> gPixels{};
rhi::ReadbackTicket gReadback;
Step gStep = Step::StartCompiled;
Capture gCapture = Capture::Render;
uint64 gRevision = 0;
usize gFixture = 0;
uint64 gGeneration = 0;
/// Generation whose first extraction was accepted; its preparation may complete over later frames.
uint64 gUpdatedGeneration = 0;
usize gMismatches = 0;
rhi::RasterStatus gLastStatus = rhi::RasterStatus::Ready;
bool gIsDone = false;
bool gHasFailed = false;
#if defined(LUDUS_PLATFORM_WEB)
core::UniquePtr<ludus::platform::Window> gWindow;
// clang-format off
EM_JS(int32, Selection, (), { const s = new URL(location.href).searchParams.get('backend'); return s === 'webgpu' ? 1 : s === 'webgl2' ? 2 : 0; });
EM_JS(void, Report, (int32 state, uint32 step, uint32 capture, uint32 generation, uint32 mismatches, uint32 center, int32 backend, uint32 status, uint32 fixture), {
    const node = document.querySelector('#status');
    node.dataset.state = state === 2 ? 'failed' : state === 1 ? 'passed' : 'loading';
    Object.assign(node.dataset, {step, capture, generation, mismatches, center, status, fixture, backend: backend === 1 ? 'webgpu' : backend === 2 ? 'webgl2' : 'native'});
    node.textContent = node.dataset.state + ' fixture=' + fixture + ' generation=' + generation + ' mismatches=' + mismatches;
});
// clang-format on
#else
int32 Selection() noexcept
{
    return 0;
}
void Report(int32, uint32, uint32, uint32, uint32, uint32, int32, uint32, uint32) noexcept {}
#endif
void Publish(int32 state) noexcept
{
    rhi::DeviceInfo information;
    static_cast<void>(rhi::GetDeviceInfo(gDevice, information));
    Report(state,
           static_cast<uint32>(gStep),
           static_cast<uint32>(gCapture),
           static_cast<uint32>(gGeneration),
           static_cast<uint32>(gMismatches),
           gExpected[FIXTURES[gFixture].IsMasked == true ? KEPT_PIXEL : CENTER_PIXEL],
           static_cast<int32>(information.Startup.SelectedBackend),
           static_cast<uint32>(gLastStatus),
           static_cast<uint32>(gFixture));
}
void Stop(bool hasPassed) noexcept
{
    gIsDone = true;
    gHasFailed = hasPassed == false;
    Publish(hasPassed == true ? 1 : 2);
#if defined(LUDUS_PLATFORM_WEB)
    emscripten_cancel_main_loop();
#endif
    static_cast<void>(rhi::Release(gDevice, gReadback));
    gActivation.Reset();
    gCompiled.Reset();
    rhi::Shutdown();
}
/// Record the rejected status for the page report and stop.
void Fail(rhi::RasterStatus status) noexcept
{
    gLastStatus = status;
    Stop(false);
}
bool IsAccepted(rhi::RasterStatus status) noexcept
{
    return status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending;
}
renderer::RenderGraphPrograms MakeCompiledPrograms() noexcept
{
    return FIXTURES[gFixture].MakePrograms(shaders::renderer_composite::Vertex(),
                                           shaders::renderer_composite::Fragment());
}
// All three triangles have the same footprint. Conventional depth increases away from the camera.
constexpr math::Vector4 PLATE{0, 0, 1, 1};
constexpr math::Vector4 FAR_PANE{0, 1, 0, .5F};
constexpr math::Vector4 NEAR_PANE{1, 0, 0, .5F};
constexpr float32 PLATE_OFFSET = .25F;
constexpr float32 PANE_OFFSET = .125F;

math::Vector4 CompositeOver(math::Vector4 front, math::Vector4 back) noexcept
{
    const float32 remaining = 1 - front.W;
    return {front.X * front.W + back.X * remaining,
            front.Y * front.W + back.Y * remaining,
            front.Z * front.W + back.Z * remaining,
            front.W + back.W * remaining};
}

bool MatchesComposite(Composite scene) noexcept
{
    math::Vector4 expected = PLATE;
    if (scene == Composite::Panes)
    {
        expected = CompositeOver(NEAR_PANE, CompositeOver(FAR_PANE, PLATE));
    }
    // At equal depth source 2 draws before source 3, even when submitted in reverse.
    if (scene == Composite::LayerOverride || scene == Composite::EqualDepth)
    {
        expected = CompositeOver(FAR_PANE, CompositeOver(NEAR_PANE, PLATE));
    }
    constexpr float32 UNORM_MAX = 255;
    // Each of two hardware blends can round the stored UNORM result.
    constexpr float32 TOLERANCE_CODES = 2;
    const StaticArray<float32, BYTES_PER_PIXEL> channels{{expected.X, expected.Y, expected.Z, expected.W}};
    // The shared triangle spans half the width and half the height. No edge crosses a pixel center.
    constexpr usize TRIANGLE_PIXELS = (WIDTH / 2) * (HEIGHT / 2) / 2;
    usize covered = 0;
    for (usize offset = 0; offset < PIXEL_BYTES; offset += BYTES_PER_PIXEL)
    {
        bool isClear = true;
        bool isComposite = true;
        for (usize channel = 0; channel < channels.GetSize(); ++channel)
        {
            const uint8 code = gExpected[offset + channel];
            isClear = isClear == true && code == gExpected[channel];
            const float32 error = static_cast<float32>(code) - channels[channel] * UNORM_MAX;
            isComposite = isComposite == true && error >= -TOLERANCE_CODES && error <= TOLERANCE_CODES;
        }
        if (isComposite == true)
        {
            ++covered;
        }
        else if (isClear == false || offset == CENTER_PIXEL)
        {
            return false;
        }
    }
    return covered == TRIANGLE_PIXELS;
}

rhi::RasterStatus UpdateScene(bool isActivation) noexcept
{
    ++gRevision;
    // Runtime values select coverage; they never select a shader configuration.
    const bool isMasked = FIXTURES[gFixture].IsMasked;
    gItems[0].Coverage =
        isMasked == true ? renderer::RenderGraphMaterial::Masked : renderer::RenderGraphMaterial::Opaque;
    gItems[0].Uniforms = isMasked == true ? BorrowedView<const float32>{gMask.GetData(), gMask.GetSize()}
                                          : BorrowedView<const float32>{};
    const Composite scene = FIXTURES[gFixture].Scene;
    const usize itemCount = scene == Composite::None ? TABLE_COUNT : COMPOSITE_ITEMS;
    if (scene != Composite::None)
    {
        gItems[0].Material.Color = PLATE;
        gItems[0].MeshToWorld.Translation.Z = scene == Composite::Blocked ? -PLATE_OFFSET : PLATE_OFFSET;
        // Reverse submission between the header and runtime. Every readback byte must stay identical.
        renderer::RenderGraphItem& nearPane = gItems[isActivation == true ? 2 : 1];
        renderer::RenderGraphItem& farPane = gItems[isActivation == true ? 1 : 2];
        nearPane.SourceId = 2;
        nearPane.Coverage = renderer::RenderGraphMaterial::Transparent;
        nearPane.Material.Color = NEAR_PANE;
        nearPane.MeshToWorld.Translation.Z = -PANE_OFFSET;
        nearPane.SortLayer = scene == Composite::LayerOverride ? -1 : 0;
        farPane.SourceId = COMPOSITE_ITEMS;
        farPane.Coverage = renderer::RenderGraphMaterial::Transparent;
        farPane.Material.Color = FAR_PANE;
        farPane.MeshToWorld.Translation.Z = scene == Composite::EqualDepth ? -PANE_OFFSET : PANE_OFFSET;
        farPane.SortLayer = 0;
    }
    renderer::RenderGraphReport report;
    if (isActivation == true)
    {
        return gActivation.Update({gMeshes.GetData(), gMeshes.GetSize()},
                                  {gItems.GetData(), itemCount},
                                  {gCameras.GetData(), gCameras.GetSize()},
                                  gRevision,
                                  renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                  report);
    }
    return gCompiled.Update({gMeshes.GetData(), gMeshes.GetSize()},
                            {gItems.GetData(), itemCount},
                            {gCameras.GetData(), gCameras.GetSize()},
                            gRevision,
                            renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                            report);
}
/// Decode a fresh copy of the embedded generation and stage it as the next candidate.
bool StageGeneration() noexcept
{
    renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
    core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
    if (package.Get() == nullptr ||
        package->Decode(FIXTURES[gFixture].Package) != renderer::RenderGraphPackageStatus::Ready)
    {
        Fail(rhi::RasterStatus::InvalidDescription);
        return false;
    }
    const rhi::RasterStatus staged = gActivation.Stage(Move(package));
    if (IsAccepted(staged) == false)
    {
        Fail(staged);
        return false;
    }
    ++gGeneration;
    return true;
}
/// Render one frame of graph and copy its exported color into gPixels; true once complete.
bool CaptureFrame(renderer::RenderGraph& inoutGraph) noexcept
{
    if (gCapture == Capture::Render)
    {
        // The browser surface starts with a zero frame target, which skips acquisition; size it every frame.
        if (rhi::SetFrameTarget(gDevice, gSurface, { .Width = WIDTH, .Height = HEIGHT }) != rhi::DeviceStatus::Ready)
        {
            Fail(rhi::RasterStatus::InvalidState);
            return false;
        }
        rhi::SubmissionToken completion;
        const rhi::RasterStatus rendered = inoutGraph.Render(gSurface, WIDTH, HEIGHT, completion);
        if (rendered == rhi::RasterStatus::NotReady)
        {
            gLastStatus = rendered;
            return false;
        }
        if (IsAccepted(rendered) == false)
        {
            Fail(rendered);
            return false;
        }
        gCapture = Capture::AwaitExport;
    }
    if (gCapture == Capture::AwaitExport)
    {
        rhi::TextureHandle texture;
        rhi::TextureAspect aspect = rhi::TextureAspect::Color;
        const rhi::RasterStatus exported = inoutGraph.GetExport(EXPORTED_COLOR, texture, aspect);
        if (exported == rhi::RasterStatus::NotReady || exported == rhi::RasterStatus::Pending)
        {
            return false;
        }
        if (exported != rhi::RasterStatus::Ready || aspect != rhi::TextureAspect::Color)
        {
            Fail(exported);
            return false;
        }
        const rhi::RasterStatus requested = rhi::RequestTextureReadback(gDevice,
                                                                        texture,
                                                                        { .Width = WIDTH, .Height = HEIGHT },
                                                                        usize{WIDTH} * BYTES_PER_PIXEL,
                                                                        gReadback);
        if (IsAccepted(requested) == false)
        {
            Fail(requested);
            return false;
        }
        gCapture = Capture::AwaitReadback;
    }
    const rhi::RasterStatus copied = rhi::CopyReadback(gDevice, gReadback, gPixels.GetData(), gPixels.GetSize());
    if (copied == rhi::RasterStatus::Pending || copied == rhi::RasterStatus::NotReady)
    {
        return false;
    }
    if (copied != rhi::RasterStatus::Ready || rhi::Release(gDevice, gReadback) != rhi::RasterStatus::Ready)
    {
        Fail(copied);
        return false;
    }
    gCapture = Capture::Render;
    return true;
}
// Every selected recipe must be ready and attributed before its first draw.
bool IsPrepared(const renderer::RenderGraphPipelineRecipe& row,
                const renderer::RenderGraphPipelineReport& report) noexcept
{
    if (row.HasRecipeKey == false || row.ReadyPipelines == 0 || row.ReadyPipelines != row.NativePipelines ||
        row.FirstUseMisses != 0 || row.DrawnPipelines != 0)
    {
        return false;
    }
    for (const renderer::RenderGraphRecipeKey& key : FIXTURES[gFixture].Recipes)
    {
        if (key.Target == report.Target && key.Technique == row.Recipe.Technique)
        {
            for (usize byte = 0; byte < key.Key.GetSize(); ++byte)
            {
                if (key.Key[byte] != row.Recipe.Key[byte])
                {
                    return false;
                }
            }
            return true;
        }
    }
    return false;
}
bool CheckPreparedRecipe(const renderer::RenderGraph& graph) noexcept
{
    renderer::RenderGraphPipelineReport report;
    const uint32 expectedCount = FIXTURES[gFixture].Scene == Composite::None ? 1 : 2;
    if (graph.GetPipelineReport(report) != rhi::RasterStatus::Ready || report.RecipeCount != expectedCount)
    {
        return false;
    }
    for (usize index = 0; index < report.RecipeCount; ++index)
    {
        if (IsPrepared(report.Recipes[index], report) == false)
        {
            return false;
        }
    }
    return true;
}
/// Advance the activation until the target generation is active and drawable.
bool AdvanceActivation() noexcept
{
    const rhi::RasterStatus polled = gActivation.Poll();
    const renderer::RenderGraphActivationReport report = gActivation.GetReport();
    if (report.Candidate == renderer::RenderGraphCandidateState::Failed ||
        report.Candidate == renderer::RenderGraphCandidateState::RestartRequired)
    {
        Fail(report.LastFailure);
        return false;
    }
    if (polled != rhi::RasterStatus::Pending && polled != rhi::RasterStatus::NotReady && IsAccepted(polled) == false)
    {
        Fail(polled);
        return false;
    }
    renderer::RenderGraph* activeOrNull = gActivation.GetActiveOrNull();
    const bool isTargetActive = report.ActiveGeneration == gGeneration && activeOrNull != nullptr;
    // Update a newly active generation once, then wait: on WebGPU its scene uploads complete over later
    // frames, and another Update would replace that pending preparation before it ever becomes drawable.
    const bool needsFirstScene =
        isTargetActive == true && activeOrNull->GetDrawableSceneRevision() == 0 && gUpdatedGeneration != gGeneration;
    if (report.Candidate == renderer::RenderGraphCandidateState::NeedsUpdate || needsFirstScene == true)
    {
        const rhi::RasterStatus updated = UpdateScene(true);
        if (updated != rhi::RasterStatus::NotReady && IsAccepted(updated) == false)
        {
            Fail(updated);
            return false;
        }
        if (IsAccepted(updated) == true && isTargetActive == true)
        {
            gUpdatedGeneration = gGeneration;
        }
    }
    return isTargetActive == true && activeOrNull->GetDrawableSceneRevision() != 0;
}
#if !defined(LUDUS_PLATFORM_WEB)
constexpr usize EXECUTION_COUNT = 3;
constexpr StaticArray<renderer::RenderGraphExecution, EXECUTION_COUNT> EXECUTIONS{
    {renderer::RenderGraphExecution::Direct,
     renderer::RenderGraphExecution::OrderedGraph,
     renderer::RenderGraphExecution::MergedOrderedGraph}};
struct LifecycleState final
{
    usize Mode = 0;
    bool ShouldPrune = false;
    uint64 Started = 0;
    StaticArray<uint64, EXECUTION_COUNT> ControlTicks{};
    StaticArray<uint64, EXECUTION_COUNT> PrunedTicks{};
    StaticArray<uint32, EXECUTION_COUNT> Skipped{};
    usize Step = 0;
    uint32 Pipelines = 0; ///< Native pipelines of the generation before the first edit.
    bool IsArmed = false;
    bool IsPreparing = false; ///< The current step's World is submitted and not drawable yet.
};
LifecycleState gLifecycle;
/// Native pipelines of the active generation; zero when a draw had to create one.
uint32 CountPreparedPipelines(const renderer::RenderGraph& graph) noexcept
{
    renderer::RenderGraphPipelineReport report;
    if (graph.GetPipelineReport(report) != rhi::RasterStatus::Ready)
    {
        return 0;
    }
    uint32 pipelines = 0;
    for (usize index = 0; index < report.RecipeCount; ++index)
    {
        if (report.Recipes[index].FirstUseMisses != 0)
        {
            return 0;
        }
        pipelines += report.Recipes[index].NativePipelines;
    }
    return pipelines;
}
/// Submit the next World edit to the active generation; true once that World is drawable.
bool AdvanceLifecycleUpdate() noexcept
{
    renderer::RenderGraph& graph = *gActivation.GetActiveOrNull();
    if (gLifecycle.IsPreparing == true)
    {
        const rhi::RasterStatus polled = gActivation.Poll();
        if (IsAccepted(polled) == false && polled != rhi::RasterStatus::NotReady)
        {
            Fail(polled);
            return false;
        }
        gLifecycle.IsPreparing = gRevision != graph.GetDrawableSceneRevision();
        return gLifecycle.IsPreparing == false;
    }
    const lifecycle::Step& step = lifecycle::STEPS[gLifecycle.Step];
    StaticArray<renderer::RenderGraphItem, lifecycle::MAX_MEMBERS> items{};
    items[0].SourceId = lifecycle::PLATE_ID;
    items[0].Material.Color = PLATE;
    items[0].MeshToWorld.Translation.Z = lifecycle::PLATE_DEPTH_OFFSET;
    items[1].SourceId = lifecycle::PANE_ID;
    items[1].Coverage = renderer::RenderGraphMaterial::Transparent;
    items[1].Material.Color = NEAR_PANE;
    items[1].MeshToWorld = lifecycle::MakePaneTransform(step);
    gCameras[0] = lifecycle::MakeCamera(step);
    renderer::RenderGraphReport report;
    const rhi::RasterStatus updated = gActivation.Update({gMeshes.GetData(), gMeshes.GetSize()},
                                                         {items.GetData(), step.Members},
                                                         {gCameras.GetData(), gCameras.GetSize()},
                                                         gRevision + 1,
                                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                         report);
    if (updated == rhi::RasterStatus::NotReady)
    {
        return false;
    }
    if (IsAccepted(updated) == false)
    {
        Fail(updated);
        return false;
    }
    ++gRevision;
    gLifecycle.IsPreparing = gRevision != graph.GetDrawableSceneRevision();
    return gLifecycle.IsPreparing == false;
}
/// Whether the plate takes part in every role as the step expects, or in none when it is absent.
bool MatchesLifecyclePlate(const lifecycle::Step& step, const renderer::RenderGraph& graph) noexcept
{
    StaticArray<renderer::SceneParticipationRecord, lifecycle::format::SCENE_ROLE_COUNT> roles;
    if (graph.GetSceneParticipation(renderer::SceneExtraction::Drawing, lifecycle::PLATE_ID, roles) == false)
    {
        return step.Members == 0;
    }
    for (const renderer::SceneParticipationRecord& record : roles)
    {
        if (lifecycle::MatchesPlate(step, record) == false)
        {
            return false;
        }
    }
    return step.Members != 0;
}
/// Compare every byte against the unpruned direct frame of this same drawing revision.
void FinishLifecycleStep() noexcept
{
    const renderer::RenderGraph& graph = *gActivation.GetActiveOrNull();
    lifecycle::Step step = lifecycle::STEPS[gLifecycle.Step];
    const usize mode = gLifecycle.Mode;
    const bool shouldSkip = gLifecycle.ShouldPrune == true && step.Pane == renderer::ScenePassActivity::SkippedEmpty;
    step.Pane = shouldSkip == true ? renderer::ScenePassActivity::SkippedEmpty : renderer::ScenePassActivity::Encoded;
    const renderer::SceneParticipationReport report =
        graph.GetSceneParticipationReport(renderer::SceneExtraction::Drawing);
    if (mode == 0 && gLifecycle.ShouldPrune == false)
    {
        gExpected = gPixels;
    }
    if (lifecycle::MatchesReport(step, report) == false || MatchesLifecyclePlate(step, graph) == false ||
        lifecycle::MatchesPixels(step, gPixels.GetData(), WIDTH, HEIGHT) == false ||
        gActivation.GetReport().ActiveGeneration != GENERATION_COUNT ||
        CountPreparedPipelines(graph) != gLifecycle.Pipelines || report.SkippedPasses != (shouldSkip == true ? 1U : 0U))
    {
        Stop(false);
        return;
    }
    for (usize index = 0; index < PIXEL_BYTES; ++index)
    {
        if (gExpected[index] != gPixels[index])
        {
            Stop(false);
            return;
        }
    }
    if (EXECUTIONS[mode] != renderer::RenderGraphExecution::Direct)
    {
        const renderer::RenderGraphExecutionReport lowering = graph.GetExecutionReport();
        const bool isAbsent = lowering.GraphPasses[lifecycle::PANE_PASS] == lifecycle::format::ABSENT;
        const usize lastWriter = shouldSkip == true ? lifecycle::OPAQUE_PASS : lifecycle::PANE_PASS;
        if (isAbsent != shouldSkip || lowering.LastPass[EXPORTED_COLOR] != lastWriter)
        {
            Stop(false);
            return;
        }
    }
    const uint64 elapsed = time::NowTicks() - gLifecycle.Started;
    gLifecycle.Started = 0;
    if (gLifecycle.ShouldPrune == false)
    {
        gLifecycle.ControlTicks[mode] += elapsed;
        gLifecycle.ShouldPrune = true;
        return;
    }
    if (EXECUTIONS[mode] == renderer::RenderGraphExecution::Direct)
    {
        lifecycle::ReportFrame(gDevice, step, report, gLifecycle.IsArmed);
    }
    gLifecycle.PrunedTicks[mode] += elapsed;
    gLifecycle.Skipped[mode] += report.SkippedPasses;
    gLifecycle.ShouldPrune = false;
    if (++gLifecycle.Mode < EXECUTION_COUNT)
    {
        return;
    }
    gLifecycle.Mode = 0;
    ++gLifecycle.Step;
    gStep = Step::UpdateLifecycle;
    if (gLifecycle.Step == lifecycle::STEP_COUNT)
    {
        for (usize index = 0; index < EXECUTION_COUNT; ++index)
        {
            std::printf("scene edits mode=%zu frames=%zu skipped=%u control_ns=%llu pruned_ns=%llu\n",
                        index,
                        lifecycle::STEP_COUNT,
                        gLifecycle.Skipped[index],
                        static_cast<unsigned long long>(gLifecycle.ControlTicks[index]),
                        static_cast<unsigned long long>(gLifecycle.PrunedTicks[index]));
        }
        Stop(true);
    }
}
#endif
void Tick() noexcept
{
    if (gIsDone == true)
    {
        return;
    }
    rhi::DeviceInfo information;
    const rhi::DeviceStatus device = rhi::GetDeviceInfo(gDevice, information);
    if (device == rhi::DeviceStatus::Pending)
    {
        return;
    }
    if (device != rhi::DeviceStatus::Ready)
    {
        Fail(rhi::RasterStatus::DeviceLost);
        return;
    }
    // Drains readback/creation completion; Pending only means other requests remain queued.
    const rhi::RasterStatus lifetime = rhi::PollLifetime(gDevice);
    if (IsAccepted(lifetime) == false && lifetime != rhi::RasterStatus::NotReady)
    {
        Fail(lifetime);
        return;
    }
    // Publish progress first, so a page that never finishes still reports where it waits.
    Publish(0);
    if (gStep == Step::StartCompiled)
    {
        // RenderGraphPrograms is tens of KiB; a temporary in this frame would take over half
        // of the browser's default 64 KiB stack, so the new-expression builds it in place.
        renderer::RenderGraphPrograms* programsOrNull =
            new (std::nothrow) renderer::RenderGraphPrograms(MakeCompiledPrograms());
        const core::UniquePtr<renderer::RenderGraphPrograms> programs{programsOrNull};
        if (programs.Get() == nullptr)
        {
            Fail(rhi::RasterStatus::OutOfMemory);
            return;
        }
        const rhi::RasterStatus initialized = gCompiled.Initialize(gDevice, FIXTURES[gFixture].MakePlan(), *programs);
        if (IsAccepted(initialized) == false)
        {
            Fail(initialized);
            return;
        }
        gStep = Step::PrepareCompiled;
    }
    if (gStep == Step::PrepareCompiled)
    {
        const rhi::RasterStatus polled = gCompiled.Poll();
        if (polled == rhi::RasterStatus::Pending || polled == rhi::RasterStatus::NotReady)
        {
            return;
        }
        if (polled != rhi::RasterStatus::Ready)
        {
            Fail(polled);
            return;
        }
        if (gCompiled.GetDrawableSceneRevision() == 0)
        {
            const rhi::RasterStatus updated = UpdateScene(false);
            if (updated != rhi::RasterStatus::NotReady && IsAccepted(updated) == false)
            {
                Fail(updated);
            }
            return;
        }
        if (CheckPreparedRecipe(gCompiled) == false)
        {
            Fail(rhi::RasterStatus::InvalidDescription);
            return;
        }
        gStep = Step::CaptureCompiled;
    }
    if (gStep == Step::CaptureCompiled)
    {
        if (CaptureFrame(gCompiled) == false)
        {
            return;
        }
        gExpected = gPixels;
        gCompiled.Reset();
        gStep = Step::StartActivation;
    }
    if (gStep == Step::StartActivation)
    {
        const rhi::RasterStatus initialized = gActivation.Initialize(gDevice,
                                                                     FIXTURES[gFixture].Identity,
                                                                     shaders::renderer_composite::Vertex(),
                                                                     shaders::renderer_composite::Fragment());
        if (initialized != rhi::RasterStatus::Ready || StageGeneration() == false)
        {
            Fail(initialized);
            return;
        }
        gStep = Step::Activate;
    }
    if (gStep == Step::Activate)
    {
        if (AdvanceActivation() == false)
        {
            return;
        }
        if (CheckPreparedRecipe(*gActivation.GetActiveOrNull()) == false)
        {
            Fail(rhi::RasterStatus::InvalidDescription);
            return;
        }
        gStep = Step::CaptureActivated;
    }
    if (gStep == Step::CaptureActivated)
    {
        if (CaptureFrame(*gActivation.GetActiveOrNull()) == false)
        {
            return;
        }
        for (usize i = 0; i < PIXEL_BYTES; ++i)
        {
            gMismatches += gPixels[i] != gExpected[i] ? 1 : 0;
        }
        // The masked graph keeps the covered half and leaves the discarded half at the cleared background.
        const Composite scene = FIXTURES[gFixture].Scene;
        const bool isDrawn = FIXTURES[gFixture].IsMasked == true
                                 ? gExpected[KEPT_PIXEL] != 0 && gExpected[DISCARDED_PIXEL] == gExpected[0]
                             : scene != Composite::None ? MatchesComposite(scene)
                                                        : gExpected[CENTER_PIXEL] != 0;
        if (gMismatches != 0 || isDrawn == false)
        {
            Stop(false);
            return;
        }
#if !defined(LUDUS_PLATFORM_WEB)
        if (gGeneration == GENERATION_COUNT && FIXTURES[gFixture].HasLifecycle == true)
        {
            // The last fixture: its World edits end the qualification.
            gLifecycle.Pipelines = CountPreparedPipelines(*gActivation.GetActiveOrNull());
            if (gLifecycle.Pipelines == 0)
            {
                Fail(rhi::RasterStatus::InvalidState);
                return;
            }
            gStep = Step::UpdateLifecycle;
            return;
        }
#endif
        if (gGeneration == GENERATION_COUNT && gFixture + 1 == FIXTURE_COUNT)
        {
            Stop(true);
            return;
        }
        if (gGeneration == GENERATION_COUNT)
        {
            // Qualify the next graph from its compiled header, with a fresh activation.
            gActivation.Reset();
            ++gFixture;
            gGeneration = 0;
            gUpdatedGeneration = 0;
            gStep = Step::StartCompiled;
            return;
        }
        if (StageGeneration() == false)
        {
            return;
        }
        gStep = Step::Activate;
    }
#if !defined(LUDUS_PLATFORM_WEB)
    if (gStep == Step::UpdateLifecycle)
    {
        if (AdvanceLifecycleUpdate() == false)
        {
            return;
        }
        gStep = Step::CaptureLifecycle;
    }
    if (gStep == Step::CaptureLifecycle && gLifecycle.Started == 0)
    {
        // Match the timing setup on both direct captures. Only the default pruned one supplies a camera sample.
        gLifecycle.IsArmed = EXECUTIONS[gLifecycle.Mode] == renderer::RenderGraphExecution::Direct &&
                             rhi::ArmGpuTiming(gDevice) == rhi::RasterStatus::Ready;
        gLifecycle.Started = time::NowTicks();
        renderer::RenderGraph& graph = *gActivation.GetActiveOrNull();
        if (graph.SetExecution(EXECUTIONS[gLifecycle.Mode]) != rhi::RasterStatus::Ready ||
            graph.SetEmptyPassPruning(gLifecycle.ShouldPrune) != rhi::RasterStatus::Ready)
        {
            Stop(false);
            return;
        }
    }
    if (gStep == Step::CaptureLifecycle && CaptureFrame(*gActivation.GetActiveOrNull()) == true)
    {
        FinishLifecycleStep();
    }
#endif
}
} // namespace
int main()
{
    gMeshes[0].Geometry = {gPositions.GetData(), gPositions.GetSize(), gIndices.GetData(), gIndices.GetSize()};
    gItems[0].SourceId = 1;
    gItems[0].Material.Color = {.25F, .5F, .75F, 1};
    rhi::WindowInfo window;
    window.Width = WIDTH;
    window.Height = HEIGHT;
#if defined(LUDUS_PLATFORM_WEB)
    ludus::platform::WindowManager manager;
    ludus::platform::WindowBase::CreateInfo settings;
    settings.Width = WIDTH;
    settings.Height = HEIGHT;
    settings.CanvasSelector = "#canvas";
    settings.CaptureBrowserInput = false;
    if (manager.Initialize({}) == false || manager.CreateWindow(settings, gWindow) == false)
    {
        return 1;
    }
    window = gWindow->GetNativeWindowInfo();
#endif
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
#if !defined(LUDUS_PLATFORM_WEB)
    description.EnableGpuTiming = true;
#endif
    const int32 selection = Selection();
    description.Selection = selection == 1   ? rhi::BackendSelection::WebGPU
                            : selection == 2 ? rhi::BackendSelection::WebGL2
                                             : rhi::BackendSelection::Auto;
    rhi::StartupInfo failure;
    const rhi::DeviceStatus started = rhi::CreateDevice({}, window, description, gDevice, gSurface, &failure);
    if (started != rhi::DeviceStatus::Ready && started != rhi::DeviceStatus::Pending)
    {
        Fail(rhi::RasterStatus::Unsupported);
        return 1;
    }
#if defined(LUDUS_PLATFORM_WEB)
    emscripten_set_main_loop(Tick, 0, 1);
#else
    // Native hosts have no browser event loop; bound the polling loop instead.
    constexpr uint64 NATIVE_TIMEOUT_SECONDS = 30;
    const uint64 start = time::NowTicks();
    while (gIsDone == false && time::NowTicks() - start < NATIVE_TIMEOUT_SECONDS * time::NANOSECONDS_PER_SECOND)
    {
        Tick();
    }
    if (gIsDone == false)
    {
        Fail(rhi::RasterStatus::Pending);
    }
#endif
#if !defined(LUDUS_PLATFORM_WEB)
    // Name the World edit that differed, for a log that shows only the exit code.
    constexpr int32 LIFECYCLE_EXIT_CODE = 10;
    if (gHasFailed == true && gStep >= Step::UpdateLifecycle)
    {
        return LIFECYCLE_EXIT_CODE + static_cast<int32>(gLifecycle.Step);
    }
#endif
    return gHasFailed == true ? 1 : 0;
}
