#include "l2_scene.h"
#include "overlay_reuse.h"
#include "renderer_composite.h"
#include "renderer_flat.h"
#include "renderer_overlay.h"
#include <ludus/foundation/base/config.h>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/logging/log_system.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <string_view>
#if defined(LUDUS_PLATFORM_WEB)
#    include <emscripten.h>
#    include <ludus/platform/base/window.h>
#endif
namespace
{
using namespace ludus::foundation;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace gt = ludus::graphics::text;
rhi::DeviceHandle gDevice;
rhi::SurfaceHandle gSurface;
rr::Renderer gRenderer;
rr::OverlayRenderer gOverlays;
rr::OverlayList gList;
gt::CoverageAtlas gAtlas;
rhi::TextureHandle gTexture;
rr::Mesh gMesh;
rr::Snapshot gSnapshot;
rr::PreparedView gView;
rr::PreparedOverlay gOverlay;
rr::OverlayStrokeFilter gStrokeFilter = rr::OverlayStrokeFilter::Tent;
constexpr logging::LogCategory LOG_OVERLAYS{"OverlayFixture"};
constexpr uint32 DISPLAY_FRAME_COUNT = 120;
constexpr uint32 PROFILE_WARMUP_FRAMES = 5;
constexpr uint32 STROKE_ROUTE_PHASES = 4;
constexpr float32 STROKE_ROUTE_STEP_PIXELS = .25F;
constexpr uint64 OVERLAY_TIMING_SCOPE = 1;
constexpr char OVERLAY_TIMING_NAME[] = "SDK/Overlay";
struct StrokeProfile final
{
    bool IsEnabled = false;
    bool HasArmedTiming = false;
    uint64 TimedFrames = 0;
    uint64 OverlayNanoseconds = 0;
    rhi::GpuScopeDescription Scope;
};
StrokeProfile gStrokeProfile;
uint32 gStep = 0, gFrames = 0;
bool gDone = false, gFailed = false;
#if defined(LUDUS_PLATFORM_WEB)
core::UniquePtr<ludus::platform::Window> gWindow;
// clang-format off
EM_JS(int32, Selection, (), { const s = new URL(location.href).searchParams.get('backend'); return s === 'webgpu' ? 1 : s === 'webgl2' ? 2 : 0; });
EM_JS(int32, SelectHardStrokes, (), { return new URL(location.href).searchParams.get('strokes') === 'hard' ? 1 : 0; });
EM_JS(int32, Paused, (), { return globalThis.__qaPause ? 1 : 0; });
EM_JS(void, Report, (int32 state, uint32 frames, int32 backend), {
    const node = document.querySelector('#status');
    node.dataset.state = state === 2 ? 'failed' : state === 1 ? 'passed' : state === 3 ? 'rendering' : 'loading';
    if (state === 3) globalThis.__qaPause = true;
    Object.assign(node.dataset, {frames, backend: backend === 1 ? 'webgpu' : backend === 2 ? 'webgl2' : 'native'});
    node.textContent = node.dataset.state + ' frames=' + frames;
});
// clang-format on
#else
int32 Selection() noexcept
{
    return 0;
}
int32 Paused() noexcept
{
    return 0;
}
void Report(int32, uint32, int32) noexcept {}
#endif
void Publish(int32 state) noexcept
{
    rhi::DeviceInfo info;
    static_cast<void>(rhi::GetDeviceInfo(gDevice, info));
    Report(state, gFrames, static_cast<int32>(info.Startup.SelectedBackend));
}
void CollectOverlayTiming() noexcept
{
    if (gStrokeProfile.HasArmedTiming == false)
    {
        return;
    }
    rhi::GpuPassTimings timings;
    if (rhi::GetGpuPassTimings(gDevice, timings) != rhi::RasterStatus::Ready ||
        timings.State == rhi::GpuTimingState::Armed || timings.State == rhi::GpuTimingState::Pending)
    {
        return;
    }
    gStrokeProfile.HasArmedTiming = false;
    uint64 overlayNanoseconds = 0;
    for (usize i = 0; i < timings.Count; ++i)
    {
        const rhi::GpuPassTiming& pass = timings.Passes[i];
        if (pass.Scope.Identity == OVERLAY_TIMING_SCOPE && pass.Timing.State == rhi::GpuTimingState::Available)
        {
            overlayNanoseconds += static_cast<uint64>(pass.Timing.DurationNanoseconds);
        }
    }
    if (overlayNanoseconds != 0 && gFrames > PROFILE_WARMUP_FRAMES)
    {
        gStrokeProfile.OverlayNanoseconds += overlayNanoseconds;
        ++gStrokeProfile.TimedFrames;
    }
}

rhi::RasterStatus DrawOverlay(const rhi::RasterPassDescription& pass) noexcept
{
    if (gStrokeProfile.HasArmedTiming == true)
    {
        const rhi::GpuScope scope(gDevice, gStrokeProfile.Scope);
        return gOverlays.Draw(gOverlay, pass);
    }
    return gOverlays.Draw(gOverlay, pass);
}

void Stop(bool isFailed) noexcept
{
    if (isFailed == true)
    {
        LUDUS_LOG_ERROR(LOG_OVERLAYS,
                        "Overlay fixture failed at display step {} after {} display frames",
                        gStep,
                        gFrames);
    }
    gDone = true;
    gFailed = isFailed;
    Publish(isFailed ? 2 : 1);
#if defined(LUDUS_PLATFORM_WEB)
    emscripten_cancel_main_loop();
#endif
    rhi::FrameInfo frame;
    if (rhi::GetFrameInfo(gDevice, gSurface, frame) == rhi::DeviceStatus::Ready)
    {
        rhi::SubmissionToken completion;
        static_cast<void>(rhi::EndFrame(gDevice, completion));
    }
    if (gStrokeProfile.IsEnabled == true && isFailed == false)
    {
        CollectOverlayTiming();
        if (gStrokeProfile.TimedFrames == 0)
        {
            LUDUS_LOG_INFO(LOG_OVERLAYS,
                           "[capability-unavailable:timestamp-queries] No overlay pass timing was available");
        }
        rhi::StorageUsage usage;
        if (rhi::GetStorageUsage(gDevice, usage) == rhi::RasterStatus::Ready)
        {
            LUDUS_LOG_INFO(
                LOG_OVERLAYS,
                "Portable raster stroke filter {} vertices {} timed frames {} mean overlay GPU ns {} "
                "peak RHI host bytes {} peak RHI resource bytes {}",
                static_cast<uint32>(gStrokeFilter),
                gList.VertexCount(),
                gStrokeProfile.TimedFrames,
                gStrokeProfile.TimedFrames == 0 ? 0 : gStrokeProfile.OverlayNanoseconds / gStrokeProfile.TimedFrames,
                usage.PeakHostBytes,
                usage.PeakResourceBytes);
        }
    }
    gOverlays.Reset();
    gRenderer.Reset();
    rhi::Shutdown();
    static_cast<void>(logging::LogSystem::Shutdown());
}
bool Accepted(rhi::RasterStatus status) noexcept
{
    return status == rhi::RasterStatus::Ready || status == rhi::RasterStatus::Pending;
}
bool Wait(rhi::RasterStatus status) noexcept
{
    if (status == rhi::RasterStatus::Pending || status == rhi::RasterStatus::NotReady)
    {
        return true;
    }
    if (status != rhi::RasterStatus::Ready)
    {
        Stop(true);
        return true;
    }
    return false;
}
void Tick() noexcept
{
    if (gDone || Paused() != 0)
    {
        return;
    }
    rhi::DeviceInfo info;
    auto device = rhi::GetDeviceInfo(gDevice, info);
    if (device == rhi::DeviceStatus::Pending)
    {
        return;
    }
    if (device != rhi::DeviceStatus::Ready)
    {
        Stop(true);
        return;
    }
    if (gFrames == DISPLAY_FRAME_COUNT)
    {
        const rhi::RasterStatus reuse = ludus::qa::AdvanceOverlayReuse(gDevice, gSurface, gOverlays);
        if (Wait(reuse) == false)
        {
            Stop(false);
        }
        return;
    }
    if (gStep == 0)
    {
        if (Accepted(gRenderer.Initialize(gDevice,
                                          ludus::shaders::renderer_flat::Vertex(),
                                          ludus::shaders::renderer_flat::Fragment())) == false)
        {
            Stop(true);
            return;
        }
        gStep = 1;
    }
    if (gStep == 1)
    {
        if (Wait(gRenderer.Poll()))
        {
            return;
        }
        if (Accepted(gRenderer.InitializeViews(ludus::shaders::renderer_composite::Vertex(),
                                               ludus::shaders::renderer_composite::Fragment())) == false)
        {
            Stop(true);
            return;
        }
        gStep = 2;
    }
    if (gStep == 2)
    {
        if (Wait(gRenderer.PollViews()))
        {
            return;
        }
        if (Accepted(gOverlays.Initialize(gDevice,
                                          ludus::shaders::renderer_overlay::Vertex(),
                                          ludus::shaders::renderer_overlay::Fragment())) == false)
        {
            Stop(true);
            return;
        }
        gStep = 3;
    }
    if (gStep == 3)
    {
        if (Wait(gOverlays.Poll()))
        {
            return;
        }
        const math::Vector3 vertices[]{{-.2F, -.2F, .5F}, {.2F, -.2F, .5F}, {.2F, .2F, .5F}, {-.2F, .2F, .5F}};
        const uint32 indices[]{0, 1, 2, 0, 2, 3};
        if (Accepted(gRenderer.CreateMesh({vertices, 4, indices, 6}, gMesh)) == false ||
            ludus::qa::BuildL2List(gList, gAtlas, gStrokeFilter) != rhi::RasterStatus::Ready ||
            Accepted(gAtlas.Publish(gDevice, gTexture)) == false)
        {
            Stop(true);
            return;
        }
        gStep = 4;
    }
    if (gStep == 4)
    {
        if (Wait(gRenderer.GetStatus(gMesh)) || Wait(rhi::GetStatus(gDevice, gTexture)))
        {
            return;
        }
        rr::SceneItem item{gMesh};
        item.SourceId = 1;
        if (gRenderer.CreateSnapshot(&item, 1, gSnapshot) != rhi::RasterStatus::Ready)
        {
            Stop(true);
            return;
        }
        gStep = 5;
    }
    if (Wait(gOverlays.Poll()))
    {
        return;
    }
    if (gStep == 5)
    {
        rr::SceneItem item{gMesh};
        item.SourceId = 1;
        item.Transform.Translation.X = (gFrames % 2 == 0) ? .4F : -.4F;
        item.Material.Color = {1, 0, 0, 1};
        if (gRenderer.ReplaceSnapshot(&item, 1, gSnapshot) != rhi::RasterStatus::Ready)
        {
            Stop(true);
            return;
        }
        rr::ViewDescription view;
        view.ScheduledUpload = true;
        rr::ViewReport report;
        const auto status = gRenderer.PrepareView(gSnapshot, view, gView, report);
        if (status == rhi::RasterStatus::CapacityExceeded)
        {
            return;
        }
        if (Accepted(status) == false)
        {
            Stop(true);
            return;
        }
        gStep = 6;
    }
    if (gStep == 6)
    {
        const float32 phasePixels = static_cast<float32>(gFrames % STROKE_ROUTE_PHASES) * STROKE_ROUTE_STEP_PIXELS;
        if (ludus::qa::BuildL2List(gList, gAtlas, gStrokeFilter, phasePixels) != rhi::RasterStatus::Ready)
        {
            Stop(true);
            return;
        }
        const rhi::RasterStatus status = gOverlays.Prepare(gList, gTexture, gOverlay);
        if (status == rhi::RasterStatus::CapacityExceeded)
        {
            return;
        }
        if (Accepted(status) == false)
        {
            Stop(true);
            return;
        }
        gStep = 7;
    }
    if (Wait(gRenderer.GetStatus(gView)) || Wait(gOverlays.GetStatus(gOverlay)))
    {
        return;
    }
    if (rhi::SetFrameTarget(gDevice, gSurface, {96, 64, 0, 0, 0, 1}) != rhi::DeviceStatus::Ready)
    {
        Stop(true);
        return;
    }
    if (gStrokeProfile.IsEnabled == true)
    {
        CollectOverlayTiming();
        if (gStrokeProfile.HasArmedTiming == false)
        {
            gStrokeProfile.HasArmedTiming = rhi::ArmGpuPassTimings(gDevice) == rhi::RasterStatus::Ready;
        }
    }
    const auto begun = rhi::BeginFrame(gDevice, gSurface);
    if (begun == rhi::DeviceStatus::Skipped)
    {
        return;
    }
    if (begun != rhi::DeviceStatus::Ready)
    {
        Stop(true);
        return;
    }
    rhi::RasterPassDescription pass;
    pass.DepthStore = rhi::RasterStore::Store;
    rhi::SubmissionToken completion;
    if (gRenderer.DrawView(gView, pass) != rhi::RasterStatus::Ready || DrawOverlay(pass) != rhi::RasterStatus::Ready ||
        rhi::EndFrame(gDevice, completion) != rhi::RasterStatus::Ready ||
        gRenderer.Release(gView) != rhi::RasterStatus::Ready || gOverlays.Release(gOverlay) != rhi::RasterStatus::Ready)
    {
        Stop(true);
        return;
    }
    ++gFrames;
    gStep = 5;
    if (gFrames == 5)
    {
        Publish(3);
    }
}
} // namespace
int main(int argumentCount, char** arguments)
{
    bool shouldUseHardStrokes = false;
    for (int i = 1; i < argumentCount; ++i)
    {
        const std::string_view argument(arguments[i]);
        if (argument == "--hard-strokes")
        {
            shouldUseHardStrokes = true;
        }
        if (argument == "--profile-strokes")
        {
            gStrokeProfile.IsEnabled = rhi::MakeGpuScope(OVERLAY_TIMING_SCOPE,
                                                         {OVERLAY_TIMING_NAME, sizeof(OVERLAY_TIMING_NAME) - 1},
                                                         gStrokeProfile.Scope);
        }
    }
#if defined(LUDUS_PLATFORM_WEB)
    shouldUseHardStrokes = SelectHardStrokes() != 0;
#endif
    gStrokeFilter = shouldUseHardStrokes == true ? rr::OverlayStrokeFilter::Hard : rr::OverlayStrokeFilter::Tent;
    rhi::WindowInfo window;
    window.Width = 96;
    window.Height = 64;
#if defined(LUDUS_PLATFORM_WEB)
    ludus::platform::WindowManager manager;
    ludus::platform::WindowBase::CreateInfo settings;
    settings.Width = 96;
    settings.Height = 64;
    settings.CanvasSelector = "#canvas";
    settings.CaptureBrowserInput = false;
    if (manager.Initialize({}) == false || manager.CreateWindow(settings, gWindow) == false)
    {
        return 1;
    }
    window = gWindow->GetNativeWindowInfo();
#endif
    static_cast<void>(logging::LogSystem::Initialize(
    {
        .EnableFile = false,
        .EnableDebugger = false,
        .Directory = {},
        .FlushIntervalMilliseconds = 0,
    }));
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.EnableGpuTiming = gStrokeProfile.IsEnabled;
    description.Selection = Selection() == 1   ? rhi::BackendSelection::WebGPU
                            : Selection() == 2 ? rhi::BackendSelection::WebGL2
                                               : rhi::BackendSelection::Auto;
    rhi::StartupInfo startup;
    const rhi::DeviceStatus started = rhi::CreateDevice({}, window, description, gDevice, gSurface, &startup);
    if (started != rhi::DeviceStatus::Ready && started != rhi::DeviceStatus::Pending)
    {
        LUDUS_LOG_ERROR(LOG_OVERLAYS,
                        "Device startup failed with status {}, error {}, requirement {}",
                        static_cast<uint32>(started),
                        static_cast<uint32>(startup.Error),
                        static_cast<uint32>(startup.UnmetRequirement));
        Stop(true);
        return 1;
    }
#if defined(LUDUS_PLATFORM_WEB)
    emscripten_set_main_loop(Tick, 0, 1);
#else
    const auto start = time::NowTicks();
    while (gDone == false && time::NowTicks() - start < 15 * time::NANOSECONDS_PER_SECOND)
    {
        Tick();
    }
    if (gDone == false)
    {
        Stop(true);
    }
#endif
    return gFailed ? 1 : 0;
}
