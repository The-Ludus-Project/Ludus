// Installed-SDK browser admission over one cooked graph and one extracted World.
#include "portable_graph.h"
#include "portable_original_compute_package.h"
#include "portable_original_hdr16_package.h"
#include "portable_original_linear8_package.h"
#include "portable_reordered_compute_package.h"
#include "portable_reordered_hdr16_package.h"
#include "portable_reordered_linear8_package.h"
#include "renderer_composite.h"
#include "renderer_flat.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/platform/base/window.h>

#include <emscripten.h>
#include <new>

namespace
{
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace shaders = ludus::shaders;
namespace cooked = ludus::render_graph_packages::portable_graph;
using Status = rhi::RasterStatus;

constexpr uint32 WIDTH = 96;
constexpr uint32 HEIGHT = 64;
constexpr usize VERTEX_COUNT = 3;
constexpr usize CONFIGURATION_COUNT = 3;
constexpr usize COLOR_CHANNELS = 4;
constexpr uint32 NO_CONFIGURATION = ~uint32{0};

constexpr StaticArray<BorrowedView<const char>, CONFIGURATION_COUNT> CONFIGURATION_NAMES{{
    {"Compute", sizeof("Compute") - 1},
    {"Hdr16", sizeof("Hdr16") - 1},
    {"Linear8", sizeof("Linear8") - 1},
}};
constexpr StaticArray<BorrowedView<const uint8>, CONFIGURATION_COUNT> ORIGINAL_PACKAGES{{
    {PORTABLE_ORIGINAL_COMPUTE_PACKAGE.GetData(), PORTABLE_ORIGINAL_COMPUTE_PACKAGE.GetSize()},
    {PORTABLE_ORIGINAL_HDR16_PACKAGE.GetData(), PORTABLE_ORIGINAL_HDR16_PACKAGE.GetSize()},
    {PORTABLE_ORIGINAL_LINEAR8_PACKAGE.GetData(), PORTABLE_ORIGINAL_LINEAR8_PACKAGE.GetSize()},
}};
constexpr StaticArray<BorrowedView<const uint8>, CONFIGURATION_COUNT> REORDERED_PACKAGES{{
    {PORTABLE_REORDERED_COMPUTE_PACKAGE.GetData(), PORTABLE_REORDERED_COMPUTE_PACKAGE.GetSize()},
    {PORTABLE_REORDERED_HDR16_PACKAGE.GetData(), PORTABLE_REORDERED_HDR16_PACKAGE.GetSize()},
    {PORTABLE_REORDERED_LINEAR8_PACKAGE.GetData(), PORTABLE_REORDERED_LINEAR8_PACKAGE.GetSize()},
}};

enum class Phase : uint8
{
    Start,
    Prepare,
    Render,
    Export,
    PresentHdr,
    Read,
    CheckRejection,
    Finish,
};

enum class Control : uint8
{
    None,
    NoRaster,
    HdrOnly,
    BreakPreparation,
};

rhi::DeviceHandle gDevice;
rhi::SurfaceHandle gSurface;
core::UniquePtr<ludus::platform::Window> gWindow;
renderer::RenderGraphActivation gActivation;
renderer::Renderer gDisplay;
renderer::Presentation gPresentation;
rhi::TextureHandle gSdrOutput;
rhi::ReadbackTicket gReadback;
rhi::DeviceInfo gDeviceInfo;
Phase gPhase = Phase::Start;
Control gControl = Control::None;
uint32 gEffective = NO_CONFIGURATION;
uint64 gRetainedGeneration = 0;
uint64 gUpdatedGeneration = 0;
constexpr uint32 OUTPUT_RESOURCE = 0;
bool isRepair = false;
bool hasDisplayViews = false;
bool hasPresentation = false;
bool hasCheckedControl = false;
StaticArray<uint8, COLOR_CHANNELS> gInitialPixel{};
StaticArray<math::Vector3, VERTEX_COUNT> gPositions{{{-.5F, -.5F, .5F}, {.5F, -.5F, .5F}, {0, .5F, .5F}}};
StaticArray<uint32, VERTEX_COUNT> gIndices{{0, 1, 2}};
constexpr uint32 MATERIAL_INDEX = 0;
renderer::SceneShaderMaterial gMaterial;
renderer::RenderGraphMesh gMesh;
renderer::RenderGraphItem gItem;
renderer::ViewDescription gCamera;

// clang-format off
EM_JS(int32, ReadSelection, (), {
    const backend = new URLSearchParams(location.search).get('backend');
    return backend === 'webgpu' ? 1 : backend === 'webgl2' ? 2 : 0;
});
EM_JS(int32, ReadControl, (), {
    const control = new URLSearchParams(location.search).get('control');
    return {noRaster : 1, hdrOnly : 2, broken : 3}[control] || 0;
});
EM_JS(int32, ShouldUseReorderedGraph, (), {
    return new URLSearchParams(location.search).has('reordered') ? 1 : 0;
});
EM_JS(float32, ReadMaterialColor, (uint32 channel), { return globalThis.worldMaterial[channel]; });
EM_JS(void, BreakNextShaderCompilation, (), { globalThis.breakNextGraphShader = true; });
EM_JS(void, ShowDevice, (int32 backend, int32 hdr, int32 compute, uint32 storage, int32 webGpuAttempted), {
    Object.assign(document.querySelector('#status').dataset, {
        backend : backend === 1 ? 'webgpu' : 'webgl2',
        hdr,
        compute,
        storage,
        webGpuAttempted,
    });
});
EM_JS(void, ShowSelection, (const char* requestOrNull, usize requestedBytes, const char* effectiveOrNull,
                              usize effectiveBytes, int32 compute, int32 storage, int32 missingShaders, int32 hdr), {
    const node = document.querySelector('#status');
    const requested = UTF8ToString(requestOrNull, requestedBytes);
    const reasons =
        [
            compute && 'compute dispatch',
            storage && 'writable shader storage',
            missingShaders && 'cooked shaders for this backend',
        ]
            .filter(Boolean);
    const effective = UTF8ToString(effectiveOrNull, effectiveBytes);
    const selection = {requested, effective, reasons, missingHdr: Boolean(hdr)};
    (globalThis.selections ||= []).push(selection);
    Object.assign(node.dataset, {requested, effective});
    if (effective === requested) {
        node.textContent = 'Rendering ' + effective + '.';
    } else if (effective) {
        node.textContent = 'Requested ' + requested + ' requires ' + reasons.join(', ') +
            (hdr ? '. Hdr16 also requires a renderable RGBA16F color attachment' : "") +
            '. Preparing ' + effective + '.';
    } else {
        node.textContent = requested + ' is unsupported on this device. Missing ' + reasons.join(', ') +
                           (hdr ? '. The HDR fallback requires an RGBA16F color attachment' : "") +
                           '. Build a compatible raster configuration or launch on a WebGPU device.';
    }
});
EM_JS(void, ShowRejectedAdmission, (), {
    document.querySelector('#status').dataset.rejectedStage = 'capability admission';
});
EM_JS(void, ShowFailure, (uint32 effective, int32 pipeline, uint32 phase, uint32 status), {
    const node = document.querySelector('#status');
    const name = [ 'Compute', 'Hdr16', 'Linear8' ][effective] || 'Render graph';
    const stage = pipeline ? 'pipeline preparation' : 'setup';
    node.textContent = name + ' failed during ' + stage + '. Fix the shader errors and rebuild ' + name +
                       '. The previous frame is retained.';
    globalThis.preparationFailure = {effective : name, stage, phase, status, message : node.textContent};
});
EM_JS(void, ShowRecipe, (const uint8* bytes, usize count), {
    const digest =
        [...HEAPU8.subarray(bytes, bytes + count)].map(value => value.toString(16).padStart(2, '0')).join("");
    document.querySelector('#status').dataset.recipe = digest;
});
EM_JS(void, ShowPixel, (uint32 red, uint32 green, uint32 blue, uint32 alpha), {
    document.querySelector('#status').dataset.pixel = [ red, green, blue, alpha ].join(',');
});
EM_JS(void, ShowDecodeError, (usize configuration, uint32 status), {
    document.querySelector('#status').textContent =
        'Decode failed for configuration ' + configuration + ' (' + status + ').';
});
EM_JS(void, ShowFrameProgress, (uint32 status, uint32 samples, uint32 revision), {
    Object.assign(document.querySelector('#status').dataset, {renderStatus:status, samples, revision});
});
EM_JS(void, ShowPhase, (uint32 phase), { document.querySelector('#status').dataset.phase = phase; });
EM_JS(void, Finish, (int32 isPassed, uint32 status), {
    const node = document.querySelector('#status');
    if (isPassed && node.dataset.effective) node.textContent = node.textContent.replace('Preparing ', 'Rendering ');
    node.dataset.state = isPassed ? 'passed' : 'failed';
    node.dataset.status = status;
});

// clang-format on

bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}

void Stop(bool hasPassed, Status status = Status::Ready) noexcept
{
    Finish(hasPassed == true ? 1 : 0, static_cast<uint32>(status));
    emscripten_cancel_main_loop();
    static_cast<void>(rhi::Release(gDevice, gReadback));
    gDisplay.Reset();
    static_cast<void>(rhi::Destroy(gDevice, gSdrOutput));
    gActivation.Reset();
    rhi::Shutdown();
}

bool Wait(Status status) noexcept
{
    if (status == Status::Pending || status == Status::NotReady)
    {
        return true;
    }
    if (status != Status::Ready)
    {
        Stop(false, status);
        return true;
    }
    return false;
}

Status Stage(usize count) noexcept
{
    StaticArray<renderer::RenderGraphBrowserConfiguration, CONFIGURATION_COUNT> configurations;
    const StaticArray<BorrowedView<const uint8>, CONFIGURATION_COUNT>& packages =
        ShouldUseReorderedGraph() == 1 ? REORDERED_PACKAGES : ORIGINAL_PACKAGES;
    for (usize i = 0; i < count; ++i)
    {
        configurations[i].Name = CONFIGURATION_NAMES[i];
        configurations[i].Package.Reset(new (std::nothrow) renderer::RenderGraphPackage);
        if (configurations[i].Package.Get() == nullptr)
        {
            return Status::OutOfMemory;
        }
        const renderer::RenderGraphPackageStatus decoded = configurations[i].Package->Decode(packages[i]);
        if (decoded != renderer::RenderGraphPackageStatus::Ready)
        {
            ShowDecodeError(i, static_cast<uint32>(decoded));
            return Status::InvalidDescription;
        }
    }
    renderer::RenderGraphBrowserSelection selection;
    const Status status = gActivation.StageBrowserConfiguration({configurations.GetData(), count}, selection);
    gEffective = selection.EffectiveIndex == renderer::RenderGraphBrowserSelection::NO_CONFIGURATION
                     ? NO_CONFIGURATION
                     : static_cast<uint32>(selection.EffectiveIndex);
    ShowSelection(selection.RequestedName.GetDataOrNull(),
                  selection.RequestedName.GetSize(),
                  selection.EffectiveName.GetDataOrNull(),
                  selection.EffectiveName.GetSize(),
                  selection.RequestedMissing.IsComputeDispatchMissing,
                  selection.RequestedMissing.IsWritableStorageMissing,
                  selection.RequestedMissing.IsCookedShaderMissing,
                  selection.FallbacksMissing.IsRgba16FloatAttachmentMissing);
    return status;
}

bool AdvanceCandidate() noexcept
{
    const Status polled = gActivation.Poll();
    const renderer::RenderGraphActivationReport report = gActivation.GetReport();
    if (report.Candidate == renderer::RenderGraphCandidateState::Failed ||
        report.Candidate == renderer::RenderGraphCandidateState::RestartRequired)
    {
        const bool hasPipelineFailure =
            report.CandidateFailureStage == renderer::RenderGraphFailureStage::PipelinePreparation;
        ShowFailure(gEffective,
                    hasPipelineFailure,
                    static_cast<uint32>(report.CandidateFailureStage),
                    static_cast<uint32>(report.LastFailure));
        if (gControl == Control::BreakPreparation && hasCheckedControl == false &&
            report.Candidate == renderer::RenderGraphCandidateState::Failed &&
            report.ActiveGeneration == gRetainedGeneration && gRetainedGeneration != 0)
        {
            gPhase = Phase::CheckRejection;
            return false;
        }
        Stop(false, report.LastFailure);
        return false;
    }
    if (IsAccepted(polled) == false && polled != Status::NotReady)
    {
        Stop(false, polled);
        return false;
    }
    renderer::RenderGraph* activeOrNull = gActivation.GetActiveOrNull();
    const bool isTargetActive = report.ActiveGeneration == report.CandidateGeneration && activeOrNull != nullptr;
    if (((isTargetActive == true && activeOrNull->GetDrawableSceneRevision() == 0) ||
         report.IsCandidateSetupReady == true) &&
        gUpdatedGeneration != report.CandidateGeneration)
    {
        renderer::RenderGraphReport sceneReport;
        renderer::SceneShaderInputs inputs;
        inputs.Materials = {&gMaterial, 1};
        const Status updated = gActivation.Update({&gMesh, 1},
                                                  {&gItem, 1},
                                                  {&gCamera, 1},
                                                  report.CandidateGeneration,
                                                  renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                                  sceneReport,
                                                  &inputs);
        if (IsAccepted(updated) == true)
        {
            gUpdatedGeneration = report.CandidateGeneration;
        }
        else if (updated != Status::NotReady)
        {
            Stop(false, updated);
        }
    }
    return isTargetActive == true && activeOrNull->GetDrawableSceneRevision() != 0;
}

bool PresentHdr(rhi::TextureHandle texture) noexcept
{
    if (hasDisplayViews == false)
    {
        if (Wait(gDisplay.Poll()) == true)
        {
            return false;
        }
        const Status views =
            gDisplay.InitializeViews(shaders::renderer_composite::Vertex(), shaders::renderer_composite::Fragment());
        if (IsAccepted(views) == false)
        {
            Stop(false, views);
            return false;
        }
        hasDisplayViews = true;
    }
    if (Wait(gDisplay.PollViews()) == true || Wait(rhi::GetStatus(gDevice, gSdrOutput)) == true)
    {
        return false;
    }
    if (hasPresentation == false)
    {
        renderer::ViewMapping mapping;
        const Status resolved =
            renderer::ResolveViewMapping({WIDTH, HEIGHT}, {0, 0, WIDTH, HEIGHT}, WIDTH, HEIGHT, mapping);
        if (Wait(resolved) == true)
        {
            return false;
        }
        const Status prepared = gDisplay.PrepareSdrPresentation(texture,
                                                                mapping,
                                                                renderer::PresentationTransfer::Linear,
                                                                rhi::RasterTarget::Rgba8Unorm,
                                                                gPresentation);
        if (IsAccepted(prepared) == false)
        {
            Stop(false, prepared);
        }
        hasPresentation = IsAccepted(prepared);
        return false;
    }
    if (Wait(gDisplay.GetStatus(gPresentation)) == true)
    {
        return false;
    }
    if (rhi::BeginFrame(gDevice, gSurface) != rhi::DeviceStatus::Ready)
    {
        Stop(false, Status::InvalidState);
        return false;
    }
    rhi::RasterPassDescription description;
    description.Color = gSdrOutput;
    const Status drawn = gDisplay.DrawPresentation(gPresentation, description);
    rhi::SubmissionToken completion;
    const Status ended = rhi::EndFrame(gDevice, completion);
    if (drawn != Status::Ready || IsAccepted(ended) == false)
    {
        Stop(false, drawn != Status::Ready ? drawn : Status::InvalidState);
        return false;
    }
    static_cast<void>(gDisplay.Release(gPresentation));
    hasPresentation = false;
    return true;
}

void CheckPixel(const StaticArray<uint8, COLOR_CHANNELS>& pixel) noexcept
{
    ShowPixel(pixel[0], pixel[1], pixel[2], pixel[COLOR_CHANNELS - 1]);
    if (hasCheckedControl == true && isRepair == false && gControl != Control::None)
    {
        for (usize i = 0; i < pixel.GetSize(); ++i)
        {
            if (pixel[i] != gInitialPixel[i])
            {
                Stop(false, Status::Failed);
                return;
            }
        }
        if (gControl == Control::BreakPreparation)
        {
            isRepair = true;
            const Status staged = Stage(CONFIGURATION_COUNT);
            if (IsAccepted(staged) == false)
            {
                Stop(false, staged);
                return;
            }
            gPhase = Phase::Prepare;
            return;
        }
        gPhase = Phase::Finish;
        return;
    }
    gInitialPixel = pixel;
    if (gControl == Control::None || isRepair == true)
    {
        gPhase = Phase::Finish;
        return;
    }
    gRetainedGeneration = gActivation.GetReport().ActiveGeneration;
    if (gControl == Control::BreakPreparation)
    {
        BreakNextShaderCompilation();
        const Status staged = Stage(CONFIGURATION_COUNT);
        if (IsAccepted(staged) == true ||
            gActivation.GetReport().Candidate == renderer::RenderGraphCandidateState::Failed)
        {
            gPhase = Phase::Prepare;
            return;
        }
        Stop(false, staged);
        return;
    }
    constexpr usize HDR_ONLY_COUNT = 2;
    const Status staged = Stage(gControl == Control::HdrOnly ? HDR_ONLY_COUNT : 1);
    if (staged != Status::Unsupported ||
        gActivation.GetReport().CandidateFailureStage != renderer::RenderGraphFailureStage::CapabilityAdmission)
    {
        Stop(false, staged);
        return;
    }
    ShowRejectedAdmission();
    gPhase = Phase::CheckRejection;
}

void Tick() noexcept
{
    ShowPhase(static_cast<uint32>(gPhase));
    switch (gPhase)
    {
        case Phase::Start: {
            const rhi::DeviceStatus deviceStatus = rhi::GetDeviceInfo(gDevice, gDeviceInfo);
            if (deviceStatus == rhi::DeviceStatus::Pending)
            {
                return;
            }
            if (deviceStatus != rhi::DeviceStatus::Ready || rhi::SetFrameTarget(gDevice,
                                                                                gSurface,
                                                                                {
                                                                                    .Width = WIDTH,
                                                                                    .Height = HEIGHT,
                                                                                }) != rhi::DeviceStatus::Ready)
            {
                Stop(false, Status::InvalidHandle);
                return;
            }
            ShowDevice(static_cast<int32>(gDeviceInfo.Startup.SelectedBackend),
                       gDeviceInfo.Profile.Raster.HdrColor,
                       gDeviceInfo.Enabled.Compute,
                       gDeviceInfo.Profile.Compute.MaxStorageBindings,
                       gDeviceInfo.Startup.WebGpu.Attempted);
            const Status initialized =
                gActivation.Initialize(gDevice,
                                       {cooked::INTERFACE_IDENTITY.GetData(), cooked::INTERFACE_IDENTITY.GetSize()},
                                       shaders::renderer_composite::Vertex(),
                                       shaders::renderer_composite::Fragment());
            if (Wait(initialized) == true)
            {
                return;
            }
            const Status staged = Stage(CONFIGURATION_COUNT);
            if (IsAccepted(staged) == false)
            {
                Stop(false, staged);
                return;
            }
            if (gEffective == 1)
            {
                const Status display =
                    gDisplay.Initialize(gDevice, shaders::renderer_flat::Vertex(), shaders::renderer_flat::Fragment());
                const Status output =
                    rhi::CreateTexture(gDevice, {WIDTH, HEIGHT, rhi::RasterFormat::Rgba8Unorm, true}, {}, gSdrOutput);
                if (IsAccepted(display) == false || IsAccepted(output) == false)
                {
                    Stop(false, IsAccepted(display) == false ? display : output);
                    return;
                }
            }
            gPhase = Phase::Prepare;
            return;
        }
        case Phase::Prepare: {
            if (AdvanceCandidate() == false)
            {
                return;
            }
            if (isRepair == true && gActivation.GetReport().ActiveGeneration == gRetainedGeneration)
            {
                Stop(false, Status::Failed);
                return;
            }
            renderer::RenderGraphPipelineReport pipeline;
            if (Wait(gActivation.GetActiveOrNull()->GetPipelineReport(pipeline)) == true)
            {
                return;
            }
            if (pipeline.RecipeCount != 1 || pipeline.Recipes[0].HasRecipeKey == false)
            {
                Stop(false, Status::InvalidDescription);
                return;
            }
            const StaticArray<uint8, ludus::content::render_graph_format::IDENTITY_BYTES>& key =
                pipeline.Recipes[0].Recipe.Key;
            ShowRecipe(key.GetData(), key.GetSize());
            gPhase = Phase::Render;
            return;
        }
        case Phase::Render: {
            renderer::RenderGraph* graphOrNull = gActivation.GetActiveOrNull();
            if (graphOrNull == nullptr)
            {
                Stop(false, Status::InvalidState);
                return;
            }
            if (rhi::SetFrameTarget(gDevice,
                                    gSurface,
                                    {
                                        .Width = WIDTH,
                                        .Height = HEIGHT,
                                    }) != rhi::DeviceStatus::Ready)
            {
                Stop(false, Status::InvalidState);
                return;
            }
            rhi::SubmissionToken completion;
            const Status rendered = graphOrNull->Render(gSurface, WIDTH, HEIGHT, completion);
            ShowFrameProgress(static_cast<uint32>(rendered),
                              graphOrNull->GetSubmittedRaySamples(),
                              static_cast<uint32>(graphOrNull->GetOutputSceneRevision()));
            if (rendered == Status::NotReady || rendered == Status::Pending)
            {
                return;
            }
            if (rendered != Status::Ready)
            {
                Stop(false, rendered);
                return;
            }
            gPhase = Phase::Export;
            return;
        }
        case Phase::CheckRejection:
            // No update or draw is issued before reading the held export again.
            if (gActivation.GetReport().ActiveGeneration != gRetainedGeneration)
            {
                Stop(false, Status::Failed);
                return;
            }
            hasCheckedControl = true;
            gPhase = Phase::Export;
            return;
        case Phase::Export:
        case Phase::PresentHdr: {
            renderer::RenderGraph* graphOrNull = gActivation.GetActiveOrNull();
            rhi::TextureHandle texture;
            rhi::TextureAspect aspect = rhi::TextureAspect::Color;
            if (graphOrNull == nullptr || Wait(graphOrNull->GetExport(OUTPUT_RESOURCE, texture, aspect)) == true)
            {
                return;
            }
            rhi::TextureDescription description;
            if (Wait(rhi::GetTextureDescription(gDevice, texture, description)) == true)
            {
                return;
            }
            if (description.Format == rhi::RasterFormat::Rgba16Float)
            {
                gPhase = Phase::PresentHdr;
                if (PresentHdr(texture) == false)
                {
                    return;
                }
                texture = gSdrOutput;
            }
            const Status requested =
                rhi::RequestTextureReadback(gDevice,
                                            texture,
                                            { .X = WIDTH / 2, .Y = HEIGHT / 2, .Width = 1, .Height = 1 },
                                            COLOR_CHANNELS,
                                            gReadback);
            if (IsAccepted(requested) == false)
            {
                Stop(false, requested);
                return;
            }
            gPhase = Phase::Read;
            return;
        }
        case Phase::Read: {
            StaticArray<uint8, COLOR_CHANNELS> pixel{};
            if (Wait(rhi::CopyReadback(gDevice, gReadback, pixel.GetData(), pixel.GetSize())) == true)
            {
                return;
            }
            if (Wait(rhi::Release(gDevice, gReadback)) == false)
            {
                CheckPixel(pixel);
            }
            return;
        }
        case Phase::Finish:
            Stop(true);
            return;
    }
}
} // namespace

int main()
{
    gControl = static_cast<Control>(ReadControl());
    gCamera.OrthographicCamera = true;
    gMesh.Geometry = {gPositions.GetData(), gPositions.GetSize(), gIndices.GetData(), gIndices.GetSize()};
    gMesh.MaterialBindings = {&MATERIAL_INDEX, 1};
    gItem.SourceId = 1;
    gMaterial.BaseColor = {ReadMaterialColor(0), ReadMaterialColor(1), ReadMaterialColor(2)};
    gItem.Material.Color = {gMaterial.BaseColor.X, gMaterial.BaseColor.Y, gMaterial.BaseColor.Z, 1};
    ludus::platform::WindowManager manager;
    ludus::platform::WindowBase::CreateInfo window;
    window.Width = WIDTH;
    window.Height = HEIGHT;
    window.CanvasSelector = "#canvas";
    window.CaptureBrowserInput = false;
    if (manager.Initialize({}) == false || manager.CreateWindow(window, gWindow) == false)
    {
        Finish(0, static_cast<uint32>(Status::InvalidState));
        return 1;
    }
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    const int32 selection = ReadSelection();
    description.Selection = selection == 1   ? rhi::BackendSelection::WebGPU
                            : selection == 2 ? rhi::BackendSelection::WebGL2
                                             : rhi::BackendSelection::Auto;
    const rhi::DeviceStatus status =
        rhi::CreateDevice({}, gWindow->GetNativeWindowInfo(), description, gDevice, gSurface);
    if (status != rhi::DeviceStatus::Ready && status != rhi::DeviceStatus::Pending)
    {
        Finish(0, static_cast<uint32>(Status::Unsupported));
        return 1;
    }
    emscripten_set_main_loop(Tick, 0, 1);
    return 0;
}
