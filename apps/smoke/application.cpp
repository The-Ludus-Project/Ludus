#include "internal/application.h"
#include "internal/renderer.h"
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/profiling/profiling.hpp>
#include <ludus/foundation/time/time.hpp>
namespace ludus::smoke
{
using namespace foundation;
using namespace graphics;
namespace
{
constexpr usize WINDOW_NODE = 0;
constexpr usize RHI_NODE = 1;
constexpr usize RENDERER_NODE = 2;
constexpr usize RHI_PROVIDERS[]{WINDOW_NODE};
constexpr usize RENDERER_PROVIDERS[]{RHI_NODE};

constexpr uint32 WAITING_FOR_RHI = 1;
constexpr uint32 WAITING_FOR_RENDERER_PREPARATION = 2;
constexpr uint32 WAITING_FOR_RENDERER_RETIREMENT = 1;

void LogBoundary(uint64 generation, const char* adapter, const char* event, const char* proof) noexcept
{
    // Keep qualification records available at Info in Release builds.
    LUDUS_LOG_DISPATCH_(Info,
                        logging::LOG_CORE,
                        "SMOKE_LIFECYCLE attempt={} adapter={} event={} proof={}",
                        generation,
                        adapter,
                        event,
                        proof);
}

[[nodiscard]] const char* GetRhiRetirementProof(rhi::Backend backend) noexcept
{
    switch (backend)
    {
        case rhi::Backend::Vulkan:
            return "vulkan-device-wait-and-release";
        case rhi::Backend::Metal:
            return "metal-command-wait-and-release";
        case rhi::Backend::Direct3D12:
            return "d3d12-fence-wait-and-release";
        case rhi::Backend::WebGPU:
            return "webgpu-callback-invalidation-device-release";
        case rhi::Backend::WebGL2:
            return "webgl2-callback-detach-context-release";
    }
    return "unknown";
}
/// Lifecycle error domain of every smoke adapter: values are rhi::StartupError codes.
constexpr uint32 STARTUP_ERROR_DOMAIN = 1;
[[nodiscard]] lifecycle::ErrorCode MakeStartupError(rhi::StartupError error) noexcept
{
    return { .Domain = STARTUP_ERROR_DOMAIN, .Value = static_cast<uint32>(error) };
}
[[nodiscard]] rhi::StartupError GetStartupError(const lifecycle::Failure& failure) noexcept
{
    LUDUS_REQUIRE(failure.Error.Domain == STARTUP_ERROR_DOMAIN);
    return static_cast<rhi::StartupError>(failure.Error.Value);
}
/// Initial size of the demo window, in logical pixels.
constexpr uint32 WINDOW_WIDTH = 800;
constexpr uint32 WINDOW_HEIGHT = 600;
} // namespace
Application::Application(RendererRetirementGate canRetireRendererOrNull) noexcept
    : mLifecycle(mNodes, mRecords, mJournal), mCanRetireRendererOrNull(canRetireRendererOrNull)
{
    mNodes[WINDOW_NODE] =
    {
        .Id = WINDOW_NODE,
        .Name = "Window",
        .ContextOrNull = this,
        .Providers = {},
        .BeginStart = startWindow,
        .PollStart = startWindow,
        .BeginStop = stopWindow,
        .PollStop = stopWindow,
    };
    mNodes[RHI_NODE] =
    {
        .Id = RHI_NODE,
        .Name = "RHI",
        .ContextOrNull = this,
        .Providers = RHI_PROVIDERS,
        .BeginStart = startRhi,
        .PollStart = pollRhi,
        .BeginStop = stopRhi,
        .PollStop = stopRhi,
    };
    mNodes[RENDERER_NODE] =
    {
        .Id = RENDERER_NODE,
        .Name = "Renderer",
        .ContextOrNull = this,
        .Providers = RENDERER_PROVIDERS,
        .BeginStart = prepareRenderer,
        .PollStart = prepareRenderer,
        .BeginStop = beginStopRenderer,
        .PollStop = pollStopRenderer,
    };
}
Application::~Application()
{
    // Async cleanup must finish while providers and the owner loop still exist.
    LUDUS_REQUIRE(mLifecycle.GetState() == lifecycle::State::Idle ||
                  mLifecycle.GetState() == lifecycle::State::Stopped);
}
lifecycle::StartResult Application::startWindow(void* contextOrNull, uint64) noexcept
{
    LUDUS_REQUIRE(contextOrNull != nullptr);
    Application& app = *static_cast<Application*>(contextOrNull);
    platform::WindowManager manager;
    if (manager.Initialize({}) == false || manager.CreateWindow(
                                               {
                                                   .Name = "Ludus demo",
                                                   .Width = WINDOW_WIDTH,
                                                   .Height = WINDOW_HEIGHT,
                                               },
                                               app.mWindow) == false)
    {
        return
        {
            .Status = lifecycle::StartStatus::Failed,
            .Error = MakeStartupError(rhi::StartupError::InvalidWindow),
        };
    }
    return {};
}
lifecycle::StartResult Application::startRhi(void* contextOrNull, uint64 generation) noexcept
{
    LUDUS_REQUIRE(contextOrNull != nullptr);
    Application& app = *static_cast<Application*>(contextOrNull);
    const rhi::StartStatus result = rhi::Start({ .Name = "Smoke App", .Version = 1 },
                                               app.mWindow->GetNativeWindowInfo(),
                                               app.mSelection,
                                               renderer::Requirements());
    LUDUS_REQUIRE(result != rhi::StartStatus::Busy);
    if (result == rhi::StartStatus::Ready || result == rhi::StartStatus::Pending)
    {
        return pollRhi(contextOrNull, generation);
    }
    return { .Status = lifecycle::StartStatus::Failed, .Error = MakeStartupError(rhi::GetStartup().Error) };
}
lifecycle::StartResult Application::pollRhi(void*, uint64) noexcept
{
    const rhi::StartupInfo startup = rhi::GetStartup();
    if (startup.State == rhi::StartupState::Ready)
    {
        return {};
    }
    if (startup.State == rhi::StartupState::Pending)
    {
        return { .Status = lifecycle::StartStatus::Pending, .WaitReason = WAITING_FOR_RHI };
    }
    return { .Status = lifecycle::StartStatus::Failed, .Error = MakeStartupError(startup.Error) };
}
lifecycle::StartResult Application::prepareRenderer(void*, uint64) noexcept
{
    const renderer::State state = renderer::Prepare();
    if (state == renderer::State::Loading)
    {
        return { .Status = lifecycle::StartStatus::Pending, .WaitReason = WAITING_FOR_RENDERER_PREPARATION };
    }
    if (state == renderer::State::Failed)
    {
        return
        {
            .Status = lifecycle::StartStatus::Failed,
            .Error = MakeStartupError(rhi::StartupError::RenderingUnavailable),
        };
    }
    return {};
}
lifecycle::StopResult Application::stopWindow(void* contextOrNull, uint64 generation) noexcept
{
    LUDUS_REQUIRE(contextOrNull != nullptr);
    Application& application = *static_cast<Application*>(contextOrNull);
    if (application.mWindow.Get() != nullptr)
    {
        LogBoundary(generation, "window", "stop-begin", "none");
        application.mWindow.Reset();
        LogBoundary(generation, "window", "released", "window-owner-reset");
    }
    return {};
}
lifecycle::StopResult Application::stopRhi(void* contextOrNull, uint64 generation) noexcept
{
    LUDUS_REQUIRE(contextOrNull != nullptr);
    Application& application = *static_cast<Application*>(contextOrNull);
    const rhi::StartupInfo startup = rhi::GetStartup();
    application.mWebGpuError = startup.WebGpu.Error;
    application.mWebGl2Error = startup.WebGL2.Error;
    LogBoundary(generation, "rhi", "stop-begin", "none");
    // Smoke owns no interop leases. Shutdown can retire the session before returning.
    rhi::Shutdown();
    const char* proof = startup.State == rhi::StartupState::Ready ? GetRhiRetirementProof(startup.SelectedBackend)
                                                                  : "partial-or-lost-session-release";
    LogBoundary(generation, "rhi", "retired", proof);
    return {};
}
lifecycle::StopResult Application::beginStopRenderer(void* contextOrNull, uint64 generation) noexcept
{
    const lifecycle::StopResult result = pollStopRenderer(contextOrNull, generation);
    if (result.Status == lifecycle::StopStatus::Pending)
    {
        LogBoundary(generation, "renderer", "stop-pending", "controlled-retirement-gate");
    }
    return result;
}
lifecycle::StopResult Application::pollStopRenderer(void* contextOrNull, uint64 generation) noexcept
{
    LUDUS_REQUIRE(contextOrNull != nullptr);
    const Application& application = *static_cast<Application*>(contextOrNull);
    if (application.mCanRetireRendererOrNull != nullptr && application.mCanRetireRendererOrNull() == false)
    {
        return { .Status = lifecycle::StopStatus::Pending, .WaitReason = WAITING_FOR_RENDERER_RETIREMENT };
    }
    const char* proof = renderer::Shutdown();
    LogBoundary(generation, "renderer", "retired", proof);
    return {};
}
void Application::pumpWindow(void* contextOrNull) noexcept
{
    LUDUS_REQUIRE(contextOrNull != nullptr);
    Application& app = *static_cast<Application*>(contextOrNull);
    if (app.mWindow.Get() != nullptr && app.mWindow->HandleEvent({}) == false)
    {
        app.mLifecycle.RequestStop();
    }
}

void Application::advanceLifecycle(bool shouldPumpWindow) noexcept
{
    const lifecycle::ProgressPump pump =
    {
        .RunOrNull = shouldPumpWindow == true ? pumpWindow : nullptr,
        .ContextOrNull = this,
    };
    const lifecycle::State state = mLifecycle.Advance(NODE_COUNT, pump);
    const lifecycle::Outcome outcome = mLifecycle.GetOutcome();
    if ((outcome == lifecycle::Outcome::StartFailed || outcome == lifecycle::Outcome::RuntimeFailed) &&
        mError == rhi::StartupError::None)
    {
        mError = GetStartupError(mLifecycle.GetFailure());
        LUDUS_LOG_ERROR(logging::LOG_CORE, "Smoke application stopped: graphics error {}", static_cast<uint32>(mError));
    }
    if (state == lifecycle::State::Ready)
    {
        mState = State::Playing;
    }
    else if (state == lifecycle::State::Starting)
    {
        mState = State::Loading;
    }
    else if (state == lifecycle::State::Stopping)
    {
        mState = State::Stopping;
    }
    else if (state == lifecycle::State::Stopped)
    {
        mFrameClock.Reset();
        mState = mError == rhi::StartupError::None         ? State::Stopped
                 : mError == rhi::StartupError::DeviceLost ? State::DeviceLost
                                                           : State::Failed;
    }
}
void Application::Shutdown() noexcept
{
    mLifecycle.RequestStop();
    advanceLifecycle(false);
}
void Application::reportRuntimeFailure(rhi::StartupError error, usize nodeId) noexcept
{
    (void)mLifecycle.ReportFailure(nodeId, MakeStartupError(error));
    advanceLifecycle(false);
}
bool Application::Start(rhi::BackendSelection selection) noexcept
{
    Shutdown();
    // Caller can retry after the owner loop finishes pending retirement.
    if (mLifecycle.GetState() != lifecycle::State::Stopped)
    {
        return false;
    }
    mSimulation = {};
    mFrames = 0;
    mError = rhi::StartupError::None;
    mWebGpuError = rhi::StartupError::None;
    mWebGl2Error = rhi::StartupError::None;
    mSelection = selection;
    const lifecycle::BeginStatus begin = mLifecycle.Begin();
    LUDUS_REQUIRE(begin != lifecycle::BeginStatus::InvalidPlan && begin != lifecycle::BeginStatus::Busy);
    if (begin != lifecycle::BeginStatus::Started)
    {
        mError = rhi::StartupError::GenerationExhausted;
        mState = State::Failed;
        return false;
    }
    advanceLifecycle(false);
    // BeginStart may have consumed the remaining budget before cleanup completed.
    return mLifecycle.GetOutcome() != lifecycle::Outcome::StartFailed;
}
State Application::Tick() noexcept
{
    if (mState != State::Loading && mState != State::Playing && mState != State::Stopping)
    {
        return mState;
    }
    LUDUS_PROFILE_SCOPE(Frame);
    advanceLifecycle(true);
    if (mState != State::Playing)
    {
        return mState;
    }
    // The one frame timestamp; suspension resets below apply before it is sampled.
    const time::Timestamp now = time::Now();
    const rhi::StartupInfo startup = rhi::GetStartup();
    if (startup.State == rhi::StartupState::Failed || startup.State == rhi::StartupState::DeviceLost)
    {
        reportRuntimeFailure(startup.Error, RHI_NODE);
        return mState;
    }
    platform::browser::WindowState input;
    // Browser input/framebuffer handling applies to any browser backend, not
    // just WebGPU. The window being a browser canvas (not the selected graphics
    // backend) is what determines whether to read browser state.
    const bool isBrowser =
        startup.SelectedBackend == rhi::Backend::WebGPU || startup.SelectedBackend == rhi::Backend::WebGL2;
    if (isBrowser == true)
    {
        (void)mWindow->SetBrowserFramebufferLimit(startup.MaxTextureDimension2D);
        (void)mWindow->GetBrowserState(input);
    }
    else
    {
        input.Visible = true;
    }
    platform::browser::InputEvent event;
    while (mWindow->PollBrowserInput(event))
    {
        // Held keys/buttons and pointer positions come from the snapshot,
        // including after queue overflow, blur and visibility transitions.
        // Platform queues InputReset when the page is hidden or blurred. A
        // hidden page stops callbacks, so the queued reset marks an interval
        // spanning hidden time. Visibility events also fire on focus/resize
        // refreshes and do not distinguish hiding from showing.
        if (event.Kind == platform::browser::EventKind::InputReset)
        {
            mFrameClock.Reset();
        }
    }
    Advance(mSimulation, input, SampleFrame(mFrameClock, now, input.Visible));
    const auto rendered = renderer::Render(input, mSimulation);
    if (rendered == rhi::FrameStatus::Failed || rendered == rhi::FrameStatus::InvalidState)
    {
        const rhi::StartupInfo failed = rhi::GetStartup();
        const bool hasRhiError = failed.Error != rhi::StartupError::None;
        reportRuntimeFailure(hasRhiError == true ? failed.Error : rhi::StartupError::RenderingUnavailable,
                             hasRhiError == true ? RHI_NODE : RENDERER_NODE);
        return mState;
    }
    if (rendered == rhi::FrameStatus::Ready)
    {
        ++mFrames;
    }
    LUDUS_PROFILE_FRAME();
    return mState;
}
} // namespace ludus::smoke
