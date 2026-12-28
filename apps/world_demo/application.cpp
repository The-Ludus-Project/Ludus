#include "internal/application.h"
#include "internal/hosted_producer.h"
#include "internal/room_shot.h"
#include <ludus/foundation/base/config.h>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/profiling/profiling.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/gameplay/sequencer/time.hpp>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/input/actions.h>
#include <ludus/platform/frame_pacing.h>
#include <ludus/platform/keyboard_sink.h>

#include <string_view>
namespace ludus::world_demo
{
namespace
{
namespace rhi = graphics::rhi;
using input::Key;
/// Initial size of the world reference window, in logical pixels.
constexpr uint32 WINDOW_WIDTH = 960;
constexpr uint32 WINDOW_HEIGHT = 640;
/// Interface actions that become flow requests: P pauses or resumes, N steps one paused tick, R restarts.
constexpr input::ActionId PAUSE_ACTION = 3;
constexpr input::ActionId STEP_ACTION = 4;
constexpr input::ActionId RESTART_ACTION = 5;
void Record(void* context, const input::KeyboardRecord& record) noexcept
{
    (void)static_cast<input::InputSystem*>(context)->Ingest(record);
}
void Reset(void* context, input::ResetReason reason, const input::FocusBaseline& baseline) noexcept
{
    static_cast<input::InputSystem*>(context)->RequestReset(reason, baseline);
}
Status RunFixtureTick(void* contextOrNull, TickInput input) noexcept
{
    LUDUS_ASSERT(contextOrNull != nullptr);
    return RunSpawnDustFixtureTick(*static_cast<GameWorld*>(contextOrNull), input);
}
Key MapKey(platform::browser::Key key) noexcept
{
    using BrowserKey = platform::browser::Key;
    switch (key)
    {
        case BrowserKey::KeyW:
            return Key::KeyW;
        case BrowserKey::KeyA:
            return Key::KeyA;
        case BrowserKey::KeyS:
            return Key::KeyS;
        case BrowserKey::KeyD:
            return Key::KeyD;
        case BrowserKey::Space:
            return Key::Space;
        case BrowserKey::KeyP:
            return Key::KeyP;
        case BrowserKey::KeyN:
            return Key::KeyN;
        case BrowserKey::KeyR:
            return Key::KeyR;
        default:
            return Key::Unknown;
    }
}
} // namespace
bool Application::Start(rhi::BackendSelection selection,
                        const char* levelBytesOrNull,
                        usize levelSize,
                        bool shouldCollectPresentationFeedback,
                        foundation::UniquePtr<platform::Window> window) noexcept
{
    Shutdown();
    mSession = Session{};
    mCameraDirector.Reset();
    if (mCameraMode == CameraMode::Sequence)
    {
        const gameplay::sequencer::SequenceStatus status = mRoomShot.Prepare();
        if (status != gameplay::sequencer::SequenceStatus::Success)
        {
            LUDUS_LOG_ERROR(logging::LOG_CORE,
                            "Cannot prepare the room sequence (status {}). Restart with the fixed camera.",
                            static_cast<uint32>(status));
            mState = AppState::Failed;
            return false;
        }
    }
    mFrame = {};
    mInputFrame = 0;
    mPresentedFrames = 0;
    mPacedPresentedFrames = 0;
    mPresentReturn = {};
    mFirstWorldActivation = {};
    mFirstRendererReady = {};
    mInitialLoadRequestDuration = {};
    mPacing.Reset();
    mHadFocus = false;
    if (mInput.IsValid() == false)
    {
        mState = AppState::Failed;
        return false;
    }
    const input::Binding bindings[] = {
        { .Action = 0, .Kind = input::ActionKind::Axis1D, .PhysicalKey = Key::KeyD },
        {
            .Action = 0,
            .Kind = input::ActionKind::Axis1D,
            .Direction = input::AxisDirection::Negative,
            .PhysicalKey = Key::KeyA,
        },
        { .Action = 1, .Kind = input::ActionKind::Axis1D, .PhysicalKey = Key::KeyW },
        {
            .Action = 1,
            .Kind = input::ActionKind::Axis1D,
            .Direction = input::AxisDirection::Negative,
            .PhysicalKey = Key::KeyS,
        },
        { .Action = 2, .PhysicalKey = Key::Space },
        { .Action = PAUSE_ACTION, .PhysicalKey = Key::KeyP },
        { .Action = STEP_ACTION, .PhysicalKey = Key::KeyN },
        { .Action = RESTART_ACTION, .PhysicalKey = Key::KeyR },
    };
    if (mInput.ReplaceBindings({bindings}) != input::BindingStatus::Ok)
    {
        mState = AppState::Failed;
        return false;
    }
    mWindow = foundation::Move(window);
    platform::WindowManager manager;
    if (mWindow.Get() == nullptr &&
        (manager.Initialize({}) == false ||
         manager.CreateWindow({ .Name = "Ludus world reference", .Width = WINDOW_WIDTH, .Height = WINDOW_HEIGHT },
                              mWindow) == false))
    {
        mState = AppState::Failed;
        return false;
    }
    mWindow->AttachKeyboardSink({ .OnRecord = Record, .OnReset = Reset, .UserData = &mInput });
    const platform::NativeWindowInfo native = mWindow->GetNativeWindowInfo();
    // Only the editor records a hosted game, so only a hosted game pays for timing queries.
    const bool isHosted = native.System == platform::WindowSystem::Hosted;
    rhi::DeviceDescription description;
    description.Selection = selection;
    description.Required.PortableRaster = true;
    description.EnableGpuTiming = isHosted;
    description.ShouldCollectPresentationFeedback = shouldCollectPresentationFeedback;
    const rhi::DeviceStatus status =
        rhi::CreateDevice({ .Name = "World reference", .Version = 1 }, native, description, mDevice, mSurface);
    mHasDevice = status == rhi::DeviceStatus::Ready || status == rhi::DeviceStatus::Pending;
    if (mHasDevice == false)
    {
        Shutdown();
        mState = AppState::Failed;
        return false;
    }
    // Without a World atlas every room draws the built-in one.
    if (mSpriteAtlas.IsValid() == false)
    {
        content::sprite_atlas::SpriteAtlasDiagnostic diagnostic;
        [[maybe_unused]] const content::sprite_atlas::SpriteAtlasStatus read =
            content::sprite_atlas::ReadSpriteAtlas(GetBuiltinSpriteAtlas(), mSpriteAtlas, diagnostic);
        LUDUS_ASSERT(read == content::sprite_atlas::SpriteAtlasStatus::Ok);
    }
    if (mFrameRenderer.SetSpriteAtlas(mSpriteAtlas) == false)
    {
        LUDUS_LOG_WARN(logging::LOG_CORE, "The actor sprite atlas is unavailable; actors draw as flat quads");
    }
    // A game that cannot answer recordings still plays; the editor reports its Starts as unsupported.
    if (isHosted == true &&
        mRecorder.Attach(native, {HOSTED_PRODUCER_NAME.data(), HOSTED_PRODUCER_NAME.size()}) == false)
    {
        LUDUS_LOG_WARN(logging::LOG_CORE, "Hosted GPU recorder could not attach; editor recordings are unavailable");
    }
    // Likewise a game that cannot answer captures still plays; the editor's requests are answered Unattached.
    if (isHosted == true &&
        mCapture.Attach(native, {HOSTED_PRODUCER_NAME.data(), HOSTED_PRODUCER_NAME.size()}) == false)
    {
        LUDUS_LOG_WARN(logging::LOG_CORE,
                       "Hosted capture bridge could not attach; editor frame captures are unavailable");
    }
    // The game flow owns progression: Boot reports its services ready, then the first room loads through
    // Preparing. The provided bytes stay alive with the caller for the application's lifetime.
    LevelReference level{ .Source = LevelSource::Provided };
    if (levelBytesOrNull != nullptr)
    {
        mSession.SetProvidedLevel(std::string_view(levelBytesOrNull, levelSize));
    }
    else if (TryMakeBuiltinLevelReference(EXAMPLE_LEVEL_ID, level) == false)
    {
        Shutdown();
        mState = AppState::Failed;
        return false;
    }
    uint64 servicesToken = 0;
    uint64 loadToken = 0;
    if (mSession.RequestFlow({ .Kind = FlowRequestKind::ServicesReady }, servicesToken) != Status::Success ||
        mSession.ProcessFlowBoundary() != Status::Success)
    {
        Shutdown();
        mState = AppState::Failed;
        return false;
    }
    // The initial load request is the Load boundary: its preflight parses the level and starts the candidate.
    const foundation::time::Timestamp loadStart = foundation::time::Now();
    const bool isLoadStarted =
        mSession.RequestFlow({ .Kind = FlowRequestKind::Load, .Level = level }, loadToken) == Status::Success &&
        mSession.ProcessFlowBoundary() == Status::Success && mSession.GetFlowState() == FlowState::Preparing;
    (void)foundation::time::TryElapsed(loadStart, foundation::time::Now(), mInitialLoadRequestDuration);
    if (isLoadStarted == false)
    {
        Shutdown();
        mState = AppState::Failed;
        return false;
    }
    mState = AppState::Loading;
    return true;
}
void Application::requestFlow(FlowRequestKind kind) noexcept
{
    FlowRequest request{ .Kind = kind };
    if (kind == FlowRequestKind::Load && TryMakeBuiltinLevelReference(EXAMPLE_LEVEL_ID, request.Level) == false)
    {
        return;
    }
#if defined(LUDUS_WORLD_NATIVE_AUDIO)
    if (kind == FlowRequestKind::Load && mRoomCuesOrNull != nullptr)
    {
        request.Level = { .Source = LevelSource::Provided };
    }
#endif
    uint64 token = 0;
    if (mSession.RequestFlow(request, token) != Status::Success)
    {
        LUDUS_LOG_WARN(logging::LOG_CORE, "Flow request {} was not admitted", static_cast<uint32>(kind));
    }
}
void Application::processFlowBoundary() noexcept
{
    const uint64 changes = mSession.GetFlow().GetChangeCount();
    if (mSession.ProcessFlowBoundary() != Status::Success)
    {
        LUDUS_LOG_ERROR(logging::LOG_CORE,
                        "Flow boundary failed in state {}",
                        static_cast<uint32>(mSession.GetFlowState()));
        return;
    }
    if (mSession.GetFlow().GetChangeCount() == changes)
    {
        return;
    }
    const FlowChange& change = mSession.GetFlow().GetLastChange();
#if defined(LUDUS_WORLD_NATIVE_AUDIO)
    if (mGameplayAudioOrNull != nullptr && change.Cause == FlowRequestKind::CandidateReady)
    {
        mGameplayAudioOrNull->Reset();
    }
    if (mRoomCuesOrNull != nullptr &&
        (change.To == FlowState::Preparing || change.Cause == FlowRequestKind::CandidateReady))
    {
        mRoomCuesOrNull->Reset();
    }
#endif
    // Activation restarts pacing: a slow activation frame is not judged against the loading schedule.
    if (change.Cause == FlowRequestKind::CandidateReady)
    {
        mSpawnDust.Reset();
        mOverlayDrawCount = 0;
        mSpriteAnimator.Reset();
        mHasCheckedSpritePoses = false;
        if (mFirstWorldActivation.Nanoseconds == 0)
        {
            mFirstWorldActivation = foundation::time::Now();
        }
        mPacing.Reset();
    }
    if (change.From == FlowState::Preparing && change.Cause == FlowRequestKind::CandidateFailed)
    {
        LUDUS_LOG_ERROR(logging::LOG_CORE,
                        "Level candidate failed; flow returned to state {}",
                        static_cast<uint32>(change.To));
    }
}
void Application::Shutdown() noexcept
{
    mSession.Shutdown();
#if defined(LUDUS_WORLD_NATIVE_AUDIO)
    if (mGameplayAudioOrNull != nullptr)
    {
        mGameplayAudioOrNull->Reset();
    }
    if (mRoomCuesOrNull != nullptr)
    {
        mRoomCuesOrNull->Reset();
    }
#endif
    mSpawnDust.Reset();
    mOverlayDrawCount = 0;
    mSpriteAnimator.Reset();
    mActorSpriteCount = 0;
    // A recording in progress ends without a Stop acknowledgement; the editor marks it incomplete.
    mRecorder.Detach();
    // An active capture is cancelled before the device it records is destroyed.
    mCapture.Detach();
    // Renderer handles must be released before the device is destroyed.
#if defined(LUDUS_WORLD_LIVE_GRAPH)
    mLiveGraphDirectory = {};
#endif
    mFrameRenderer.Reset();
    mIsRendererReady = false;
    if (mHasDevice == true)
    {
        (void)rhi::DestroyDevice(mDevice);
        mHasDevice = false;
    }
    mDevice = {};
    mSurface = {};
    mWindow.Reset();
    mState = AppState::Stopped;
    mInput.RequestReset(input::ResetReason::FocusLost, {});
}
void Application::browserInput(const platform::browser::WindowState& window) noexcept
{
    const bool focused = window.Focused && window.Visible;
    if (focused != mHadFocus)
    {
        input::FocusBaseline baseline;
        baseline.Focused = focused;
        for (usize index = 1; index < static_cast<usize>(platform::browser::Key::Count); ++index)
        {
            const auto mapped = MapKey(static_cast<platform::browser::Key>(index));
            if (mapped != Key::Unknown)
            {
                baseline.Keys[input::KeyIndex(mapped)] = window.Keys[index];
            }
        }
        mInput.RequestReset(focused ? input::ResetReason::FocusEntered : input::ResetReason::FocusLost, baseline);
        mSession.Driver.Interrupt();
        mHadFocus = focused;
    }
    platform::browser::InputEvent event;
    while (mWindow->PollBrowserInput(event))
    {
        const auto mapped = MapKey(event.PhysicalKey);
        if ((event.Kind == platform::browser::EventKind::KeyDown ||
             event.Kind == platform::browser::EventKind::KeyUp) &&
            mapped != Key::Unknown && focused)
        {
            (void)mInput.Ingest(
            {
                .Transition = event.Kind == platform::browser::EventKind::KeyDown ? input::KeyTransition::Down
                                                                                  : input::KeyTransition::Up,
                .PhysicalKey = mapped,
                .Repeat = event.Repeat,
            });
        }
        if (event.Kind == platform::browser::EventKind::InputReset)
        {
            input::FocusBaseline baseline;
            baseline.Focused = focused;
            for (usize index = 1; index < static_cast<usize>(platform::browser::Key::Count); ++index)
            {
                const auto key = MapKey(static_cast<platform::browser::Key>(index));
                if (key != Key::Unknown)
                {
                    baseline.Keys[input::KeyIndex(key)] = window.Keys[index];
                }
            }
            // Platform queues InputReset when the page is hidden or blurred. A hidden page stops
            // callbacks, so this queued reset also drops the frame baseline and hidden time never
            // becomes catch-up ticks. Visibility events also fire on focus/resize refreshes.
            mInput.RequestReset(focused ? input::ResetReason::ExplicitLive : input::ResetReason::FocusLost, baseline);
            mSession.Driver.Interrupt();
        }
    }
    // Reconcile held states even when the platform event queue overflowed.
    for (usize index = 1; index < static_cast<usize>(platform::browser::Key::Count); ++index)
    {
        const auto mapped = MapKey(static_cast<platform::browser::Key>(index));
        if (mapped != Key::Unknown && focused && mInput.GetLiveDown(mapped) != window.Keys[index])
        {
            (void)mInput.Ingest(
            {
                .Transition = window.Keys[index] ? input::KeyTransition::Down : input::KeyTransition::Up,
                .PhysicalKey = mapped,
            });
        }
    }
}
Application::FramePreparation Application::prepareRender(const platform::browser::WindowState& window) noexcept
{
    if (rhi::PollLifetime(mDevice) == rhi::RasterStatus::Failed)
    {
        return FramePreparation::Failed;
    }
    const rhi::RasterStatus updated = mFrameRenderer.Update(mFrame,
                                                            window.FramebufferWidth,
                                                            window.FramebufferHeight,
                                                            nullptr,
                                                            {mOverlayDraws.GetData(), mOverlayDrawCount},
                                                            {mActorSprites.GetData(), mActorSpriteCount});
    if (updated != rhi::RasterStatus::Ready && updated != rhi::RasterStatus::NotReady)
    {
        // This is a presentation failure, never an authoritative simulation fault.
        return FramePreparation::Failed;
    }
    const rhi::DeviceStatus target = rhi::SetFrameTarget(mDevice,
                                                         mSurface,
                                                         {
                                                             .Width = window.FramebufferWidth,
                                                             .Height = window.FramebufferHeight,
                                                         });
    if (target != rhi::DeviceStatus::Ready)
    {
        return target == rhi::DeviceStatus::Skipped ? FramePreparation::Skipped : FramePreparation::Failed;
    }
    return FramePreparation::Ready;
}
bool Application::present() noexcept
{
    // The selected renderer owns surface acquisition and presentation.
    rhi::SubmissionToken completion;
    const rhi::RasterStatus presented = mFrameRenderer.Present(mSurface, completion);
    if (presented != rhi::RasterStatus::Ready)
    {
        return presented == rhi::RasterStatus::NotReady;
    }
    // A diagnostic reading for --pacing-report, independent of the frame's one simulation timestamp.
    mPresentReturn = foundation::time::Now();
    ++mPresentedFrames;
    return true;
}
void Application::RecordPacing(PacingReport& inoutReport, PacingRecord record) const noexcept
{
    if (record.HasPresented == true)
    {
        record.PresentReturn = mPresentReturn;
        (void)rhi::GetPresentationFeedback(mDevice, mSurface, 0, record.Display);
    }
    inoutReport.Poll(mDevice, mSurface);
    inoutReport.Record(record);
}
platform::PaceResult Application::Pace(const platform::PacingClock& clock) noexcept
{
    const bool hasPresented = mPresentedFrames != mPacedPresentedFrames;
    mPacedPresentedFrames = mPresentedFrames;
#if LUDUS_TARGET_OS == LUDUS_OS_WEB
    (void)hasPresented;
    (void)clock;
    return {};
#else
    if (mState == AppState::Stopped || mState == AppState::Failed)
    {
        return {};
    }
    return mPacing.Pace(clock, hasPresented);
#endif
}
AppState Application::Frame() noexcept
{
    if (mState == AppState::Stopped || mState == AppState::Failed)
    {
        return mState;
    }
    mIsPresentPending = false;
    mHasReachedRender = false;
    mIsRecordingFrame = false;
    const uint64 presentedBefore = mPresentedFrames;
    AppState state = runFrame();
#if defined(LUDUS_WORLD_NATIVE_AUDIO)
    // Pending device, loading and skipped-render callbacks all pass here, even with zero ticks.
    if (mGameplayAudioOrNull != nullptr)
    {
        mGameplayAudioOrNull->Service();
    }
#endif
    // Presentation can wait for a drawable. A separate scope keeps that wait out of WorldFrame's frame work.
    if (mIsPresentPending == true)
    {
        LUDUS_PROFILE_SCOPE(WorldPresent);
        if (present() == false)
        {
            Shutdown();
            mState = AppState::Failed;
            state = mState;
        }
    }
    const bool hasPresented = mPresentedFrames != presentedBefore;
    if (mIsRecordingFrame == true)
    {
        // A Shutdown during the frame detaches the recorder, which then ignores EndFrame.
        mRecorder.EndFrame(hasPresented);
        mCapture.EndFrame();
    }
    // The frame marker observes presented frames. A frame the renderer refused (for example while earlier
    // frames are still in flight) still ran simulation and extraction, so it is marked separately. Two
    // conditions, not an else chain: both marks expand to ((void)0) without profiling, which
    // bugprone-branch-clone reports for identical branches.
    if (hasPresented == true)
    {
        LUDUS_PROFILE_FRAME();
    }
    if (hasPresented == false && mHasReachedRender == true)
    {
        LUDUS_PROFILE_MARK(WorldUnpresentedFrame);
    }
    return state;
}
AppState Application::runFrame() noexcept
{
    LUDUS_PROFILE_SCOPE(WorldFrame);
    if (mWindow->HandleEvent({}) == false)
    {
        Shutdown();
        return mState;
    }
    // A minimized or occluded window paces at the hidden rate, also during startup and loading.
    const bool isWindowVisible = mWindow->GetVisibility() == platform::WindowVisibility::Visible;
    mPacing.SetVisible(isWindowVisible);
    // The one frame timestamp; lifecycle resets below apply before the driver samples it.
    const foundation::time::Timestamp now = foundation::time::Now();
    // Service resources once, even on held/loading frames. Later input boundaries only select transitions.
    const Status loadStatus = mSession.PollLoad();
    if (loadStatus != Status::Success)
    {
        LUDUS_LOG_ERROR(logging::LOG_CORE,
                        "Level preparation failed (status {}). Check the room identity and capacity, then retry.",
                        static_cast<uint32>(loadStatus));
    }
    // Session replacement resets the driver, so the replacement starts from a zero-elapsed baseline.
    processFlowBoundary();
    if (mSession.GetFlowState() == FlowState::Frontend && mSession.GetLoadStage() == LoadStage::Failed)
    {
        // An initial rejection has no retained room that can accept restart input.
        Shutdown();
        mState = AppState::Failed;
        return mState;
    }
    rhi::DeviceInfo device;
    const rhi::DeviceStatus deviceStatus = rhi::GetDeviceInfo(mDevice, device);
    if (deviceStatus == rhi::DeviceStatus::Pending)
    {
        return mState;
    }
    if (deviceStatus != rhi::DeviceStatus::Ready)
    {
        Shutdown();
        mState = AppState::Failed;
        return mState;
    }
    // Between frames: answer the editor's recording requests and arm the frame presented after this scope.
    mRecorder.BeginFrame(mDevice);
    mCapture.BeginFrame(mDevice);
    mIsRecordingFrame = true;
    return playFrame(device.Startup, isWindowVisible, now);
}
AppState
Application::playFrame(const rhi::StartupInfo& startup, bool isWindowVisible, foundation::time::Timestamp now) noexcept
{
    mSelectedBackend = startup.SelectedBackend;
    const rhi::RasterStatus prepared = mFrameRenderer.Prepare(mDevice);
    if (mIsRendererReady == false && prepared == rhi::RasterStatus::Ready)
    {
        mFirstRendererReady = foundation::time::Now();
#if defined(LUDUS_WORLD_LIVE_GRAPH)
        if (mLiveGraphDirectory.IsEmpty() == false && mFrameRenderer.EnableLiveGraph(mLiveGraphDirectory) == false)
        {
            LUDUS_LOG_WARN(logging::LOG_CORE,
                           "Cannot watch --live-graph. Create a readable directory and restart "
                           "the player. Continuing with the ordinary viewport.");
        }
        mLiveGraphDirectory = {};
#endif
        if (mSelectedBackend == rhi::Backend::Direct3D12)
        {
            rhi::MeasurementAdapter adapter;
            if (rhi::GetMeasurementAdapter(mDevice, adapter) == rhi::RasterStatus::Ready &&
                adapter.SoftwareKnown == true)
            {
                const std::string_view kind = adapter.Software == true ? "software" : "hardware";
                LUDUS_LOG_INFO(foundation::logging::LOG_CORE,
                               "World renderer: Direct3D 12 {} adapter '{}'",
                               kind,
                               adapter.Name);
            }
        }
    }
    mIsRendererReady = prepared == rhi::RasterStatus::Ready;
    if (mIsRendererReady == false && prepared != rhi::RasterStatus::Pending)
    {
        Shutdown();
        mState = AppState::Failed;
        return mState;
    }
    platform::browser::WindowState window;
    const bool browser =
        startup.SelectedBackend == rhi::Backend::WebGPU || startup.SelectedBackend == rhi::Backend::WebGL2;
    if (browser)
    {
        (void)mWindow->SetBrowserFramebufferLimit(startup.MaxTextureDimension2D);
        (void)mWindow->GetBrowserState(window);
        browserInput(window);
    }
    else
    {
        const auto native = mWindow->GetNativeWindowInfo();
        // Like a hidden browser page, a hidden native window drops simulation time instead of ticking.
        window.Visible = isWindowVisible;
        window.FramebufferWidth = native.Width;
        window.FramebufferHeight = native.Height;
    }
    if (mIsRendererReady == false || mSession.World().IsBuilt() == false)
    {
        return mState;
    }
    mState = AppState::Playing;
    if (mInput.ConsumeStep(++mInputFrame) != input::StepStatus::Ok)
    {
        Shutdown();
        mState = AppState::Failed;
        return mState;
    }
    input::ActionState actions[6];
    for (input::ActionId index = 0; index < 6; ++index)
    {
        (void)mInput.GetAction(index, actions[index]);
    }
    // UI owns these frame edges before the gameplay bridge samples its actions. They become typed flow requests,
    // applied at the boundary below so a pause holds this frame's ticks.
    const FlowState flowState = mSession.GetFlowState();
    if (actions[PAUSE_ACTION].Pressed && (flowState == FlowState::Playing || flowState == FlowState::Paused))
    {
        requestFlow(flowState == FlowState::Playing ? FlowRequestKind::Pause : FlowRequestKind::Resume);
    }
    if (actions[RESTART_ACTION].Pressed)
    {
        requestFlow(FlowRequestKind::Load);
    }
    processFlowBoundary();
    GameWorld& world = mSession.World();
    const TickCallback tick = mSpawnDustFixture == SpawnDustFixture::Off
                                  ? MakeWorldTickCallback(world)
                                  : TickCallback{ .Run = RunFixtureTick, .ContextOrNull = &world };
    if (actions[STEP_ACTION].Pressed == true && mSession.GetFlowPolicy().CanStep == true)
    {
        if (mSpawnDustFixture == SpawnDustFixture::Off)
        {
            (void)mSession.StepFlow();
        }
        else
        {
            (void)mSession.Driver.Step(tick);
        }
    }
    TickInput input
    {
        .Axis = {actions[0].Value, actions[1].Value},
        .IsHeld = actions[2].Value != 0,
        .IsPressed = actions[2].Pressed,
        .IsReleased = actions[2].Released,
        .IsCancelled = actions[0].Cancelled == true || actions[1].Cancelled == true || actions[2].Cancelled == true,
    };
    if (mSession.Driver.Advance(tick, now, input, window.Visible) != Status::Success)
    {
        LUDUS_LOG_ERROR(logging::LOG_CORE, "Simulation fault at tick {}", mSession.World().GetTick());
    }
    // Stalls and regressions stay visible in diagnostics even though the simulation discards them.
    const foundation::time::FrameSample& frameSample = mSession.Driver.GetFrameSample();
    if (frameSample.Status == foundation::time::TimeStatus::ClockRegression)
    {
        LUDUS_LOG_WARN(logging::LOG_CORE, "Frame clock regressed; no simulation time accepted");
    }
    else if (frameSample.Discarded.Nanoseconds != 0)
    {
        LUDUS_LOG_INFO(logging::LOG_CORE,
                       "Frame stall discarded {} ns beyond the accepted delta",
                       frameSample.Discarded.Nanoseconds);
    }
    // Advance and drain event delivery even if image acquisition is skipped.
    mSpawnDust.Update(world);
#if defined(LUDUS_WORLD_NATIVE_AUDIO)
    if (mGameplayAudioOrNull != nullptr)
    {
        mGameplayAudioOrNull->Deliver(world,
                                      MakeBorrowedView(world.GetOutbox()),
                                      mSession.GetFlowState() != FlowState::Playing);
    }
#endif
    if (mSession.Driver.GetMode() != TickMode::Faulted)
    {
        const TickDriver& driver = mSession.Driver;
        const bool hasFrame = mCameraMode == CameraMode::Sequence
                                  ? mRoomShot.Extract(world,
                                                      driver,
                                                      mInputFrame,
                                                      RoomShot::GetPlayhead(world.GetTick(), driver),
                                                      mCameraDirector,
                                                      mFrame)
                                  : world.ExtractPresentation(driver,
                                                              mInputFrame,
                                                              mCameraMode == CameraMode::Follow,
                                                              mCameraDirector,
                                                              mFrame);
        if (hasFrame == false)
        {
            LUDUS_LOG_WARN(logging::LOG_CORE,
                           "View unavailable at tick {}. Keeping the last frame. Press R to restart.",
                           world.GetTick());
        }
        else
        {
            if (mSpawnDustFixture != SpawnDustFixture::Baseline)
            {
                mOverlayDrawCount = mSpawnDust.WriteDraws(mOverlayDraws);
            }
            // Presentation phase: the committed extraction selects the actors and the presentation clock their
            // frames. A paused game accepts no time, so its sprites hold.
            const bool isAdvancing = driver.GetMode() == TickMode::Playing && window.Visible == true;
            mSpriteAnimator.Advance(mFrame, isAdvancing == true ? frameSample.Elapsed : foundation::time::Duration{});
            if (mHasCheckedSpritePoses == false)
            {
                mHasCheckedSpritePoses = true;
                if (AreSpritePosesInAtlas(mFrame, mSpriteAtlas) == false)
                {
                    LUDUS_LOG_WARN(logging::LOG_CORE,
                                   "A Sprite pose in this room names a frame that this run's sprite atlas does not "
                                   "have; the actor plays its clip instead. Start the room by itself to use its own "
                                   "Sprite atlas, or pin a frame of the first room's atlas.");
                }
            }
            mActorSpriteCount = mSpriteAnimator.WriteSprites(mFrame, mSpriteAtlas, mActorSprites);
        }
    }
#if defined(LUDUS_WORLD_NATIVE_AUDIO)
    if (mRoomCuesOrNull != nullptr)
    {
        RoomCues& cues = *mRoomCuesOrNull;
        const input::KeyboardSnapshot& keyboard = mInput.GetKeyboardSnapshot();
        if (mSession.GetFlowState() == FlowState::Preparing || world.GetNextLevel().View().empty() == false ||
            keyboard.Focused == false || window.Visible == false)
        {
            cues.Reset();
        }
        else
        {
            cues.Update(world, ReadCueRequest(keyboard));
        }
        // The fixed-shot pilot and Spawn fixture are mutually exclusive.
        mOverlayDrawCount = WriteCompanion(cues.GetAnswer(), cues.GetOptions().Companion, mOverlayDraws);
    }
#endif
    for ([[maybe_unused]] const PresentationEvent& event : world.GetOutbox())
    {
        LUDUS_LOG_INFO(logging::LOG_CORE,
                       "World {} tick {} event {}",
                       event.World,
                       event.Tick,
                       static_cast<uint32>(event.Kind));
    }
    world.ConsumeOutbox();
    // The reference game posts no addressed commands; consuming keeps their reserved outcome capacity free.
    mSession.World().ConsumeCommandOutcomes();
    mSession.ConsumeRetiredCommandOutcomes();
#if defined(LUDUS_WORLD_LIVE_GRAPH)
    // After extraction, before Update or any surface acquisition. Use the outer frame's one timestamp.
    if (LiveGraph* graphOrNull = mFrameRenderer.GetLiveGraphOrNull(); graphOrNull != nullptr)
    {
        graphOrNull->Service(mInputFrame, now, window.FramebufferWidth, window.FramebufferHeight);
    }
#endif
    mHasReachedRender = true;
    const FramePreparation preparation = prepareRender(window);
    if (preparation == FramePreparation::Failed)
    {
        Shutdown();
        mState = AppState::Failed;
    }
    mIsPresentPending = preparation == FramePreparation::Ready;
    return mState;
}
} // namespace ludus::world_demo
