#pragma once
#include "actor_sprites.h"
#include "frame_pacing.h"
#include "frame_renderer.h"
#include "room_shot.h"
#include "spawn_dust.h"
#include "world.h"
#if defined(LUDUS_WORLD_NATIVE_AUDIO)
#    include "gameplay_audio.h"
#    include "room_cues.h"
#endif
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/gameplay/camera/director.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/hosted_capture.h>
#include <ludus/graphics/rhi/hosted_recorder.h>
#include <ludus/graphics/rhi/rhi.h>
#include <ludus/input/keyboard.h>
#include <ludus/platform/base/window.h>
#include <ludus/platform/browser/window.h>
#include <ludus/platform/frame_pacing.h>
namespace ludus::world_demo
{
/// One owner of the camera for a run.
enum class CameraMode : uint8
{
    Fixed,
    Follow,
    Sequence
};
enum class AppState : uint8
{
    Stopped,
    Loading,
    Playing,
    Failed
};
/// Optional fixed-tick Spawn in the first room, with a matching baseline for visual comparison.
enum class SpawnDustFixture : uint8
{
    Off,
    Visible,
    Baseline
};
/// The World-demo player: one window, one explicit RHI device and the engine Renderer.
///
/// In a hosted window (`LUDUS_HOSTED_WINDOW`, Play in the editor's World viewport) the
/// device is created with GPU timing and a HostedGpuRecorder answers the editor's GPU
/// recordings with the Renderer's named viewport passes. The game never arms pass timing
/// itself; the recorder owns it. A HostedGraphicsCapture answers the editor's frame captures
/// with the game's own device, writing under the editor's capture directory.
class Application final
{
public:
    /// Optionally supply an owned window for a host-driven event loop.
    [[nodiscard]] bool Start(graphics::rhi::BackendSelection selection = graphics::rhi::BackendSelection::Auto,
                             const char* levelBytesOrNull = nullptr,
                             usize levelSize = 0,
                             bool shouldCollectPresentationFeedback = false,
                             foundation::UniquePtr<platform::Window> window = {}) noexcept;
#if defined(LUDUS_WORLD_LIVE_GRAPH)
    /// Call after Start and before Frame. Directory storage must survive renderer setup.
    LUDUS_INLINE void SetLiveGraphDirectory(foundation::BorrowedView<const char> directory) noexcept
    {
        mLiveGraphDirectory = directory;
    }
    [[nodiscard]] LUDUS_INLINE LiveGraphReport GetLiveGraphReport() noexcept
    {
        const LiveGraph* graphOrNull = mFrameRenderer.GetLiveGraphOrNull();
        return graphOrNull == nullptr ? LiveGraphReport{} : graphOrNull->GetReport();
    }
#endif
#if defined(LUDUS_WORLD_NATIVE_AUDIO)
    /// Borrow the optional gameplay owner through Shutdown. The room pilot uses a separate run.
    LUDUS_INLINE void SetGameplayAudio(GameplayAudio& inoutAudio) noexcept
    {
        mGameplayAudioOrNull = &inoutAudio;
    }
    /// Borrow for this run. The caller keeps the pilot and its audio device alive through Shutdown.
    LUDUS_INLINE void SetRoomCues(RoomCues& inoutCues) noexcept
    {
        mRoomCuesOrNull = &inoutCues;
    }
#endif
    /// Draw actors from this atlas instead of the built-in one, in every room of the run. Call before Start.
    /// @param atlas Atlas accepted by TryReadLevelSprites; its bytes must stay unchanged through Shutdown.
    LUDUS_INLINE void SetSpriteAtlas(const content::sprite_atlas::SpriteAtlasView& atlas) noexcept
    {
        mSpriteAtlas = atlas;
    }
    void RecordPacing(PacingReport& inoutReport, PacingRecord record) const noexcept;
    [[nodiscard]] AppState Frame() noexcept;
    void Shutdown() noexcept;
    /// Select before Start so the sequence can prepare outside the frame loop.
    LUDUS_INLINE void SetCameraMode(CameraMode mode) noexcept
    {
        mCameraMode = mode;
    }
    LUDUS_INLINE void SetSpawnDustFixture(SpawnDustFixture fixture) noexcept
    {
        mSpawnDustFixture = fixture;
    }
    [[nodiscard]] const Session& GetSession() const noexcept
    {
        return mSession;
    }
    [[nodiscard]] uint64 GetPresentedFrames() const noexcept
    {
        return mPresentedFrames;
    }
    [[nodiscard]] AppState GetState() const noexcept
    {
        return mState;
    }
    /// Select the native frame-rate cap; zero keeps swapchain pacing with idle waits (see platform::LoopPacing).
    /// @return false for an out-of-range cap, preserving the previous one.
    [[nodiscard]] LUDUS_INLINE bool SetFrameRateLimit(uint32 framesPerSecond) noexcept
    {
        return mPacing.Configure({ .Limit = framesPerSecond });
    }
    /// Pace the native outer loop after Frame(). Browser builds, stopped and failed applications
    /// return Disabled without waiting: browsers pace with presentation callbacks.
    [[nodiscard]] platform::PaceResult Pace(const platform::PacingClock& clock) noexcept;
    /// Reading taken when the latest presented frame's EndFrame returned (CPU side, not scanout).
    [[nodiscard]] foundation::time::Timestamp GetLastPresentReturn() const noexcept
    {
        return mPresentReturn;
    }
    /// First activation of a built World, on the same clock as presentation.
    [[nodiscard]] LUDUS_INLINE foundation::time::Timestamp GetFirstWorldActivation() const noexcept
    {
        return mFirstWorldActivation;
    }
    /// First successful renderer preparation on this run.
    [[nodiscard]] LUDUS_INLINE foundation::time::Timestamp GetFirstRendererReady() const noexcept
    {
        return mFirstRendererReady;
    }
    /// Initial Session load request, including World text decode and validation.
    [[nodiscard]] LUDUS_INLINE foundation::time::Duration GetInitialLoadRequestDuration() const noexcept
    {
        return mInitialLoadRequestDuration;
    }
    /// Unit-quad upload submission through the renderer's first Ready poll.
    [[nodiscard]] LUDUS_INLINE foundation::time::Duration GetQuadReadyDuration() const noexcept
    {
        return mFrameRenderer.GetQuadReadyDuration();
    }
    /// Backend chosen by the device; meaningful once the device has reported Ready.
    [[nodiscard]] graphics::rhi::Backend GetSelectedBackend() const noexcept
    {
        return mSelectedBackend;
    }

private:
    [[nodiscard]] AppState playFrame(const graphics::rhi::StartupInfo& startup,
                                     bool isWindowVisible,
                                     foundation::time::Timestamp now) noexcept;
    /// How far one frame got before presentation.
    enum class FramePreparation : uint8
    {
        /// A device or renderer failure; the application shuts down.
        Failed,
        /// The surface target is unavailable this frame; nothing is presented.
        Skipped,
        /// The frame target is set; present() submits the frame.
        Ready,
    };
    /// Run one frame's events, simulation, extraction and renderer update inside the WorldFrame scope.
    [[nodiscard]] AppState runFrame() noexcept;
    /// Update the renderer and set the frame target. Presentation is left to present().
    [[nodiscard]] FramePreparation prepareRender(const platform::browser::WindowState& window) noexcept;
    /// Acquire the surface and present the prepared frame.
    /// @return False on a presentation failure; true when the frame presented or the renderer was not ready.
    [[nodiscard]] bool present() noexcept;
    void browserInput(const platform::browser::WindowState& window) noexcept;
    /// Admit a game flow request; a Load restarts the example room.
    void requestFlow(FlowRequestKind kind) noexcept;
    /// Run a flow boundary and apply its presentation consequences.
    void processFlowBoundary() noexcept;
    input::InputSystem mInput;
    foundation::UniquePtr<platform::Window> mWindow;
    Session mSession;
#if defined(LUDUS_WORLD_NATIVE_AUDIO)
    GameplayAudio* mGameplayAudioOrNull = nullptr;
    RoomCues* mRoomCuesOrNull = nullptr;
#endif
    gameplay::camera::CameraDirector mCameraDirector;
    RenderFrame mFrame;
    SpawnDust mSpawnDust;
    SpawnDustDraws mOverlayDraws;
    usize mOverlayDrawCount = 0;
    SpawnDustFixture mSpawnDustFixture = SpawnDustFixture::Off;
    content::sprite_atlas::SpriteAtlasView mSpriteAtlas;
    SpriteAnimator mSpriteAnimator;
    ActorSprites mActorSprites;
    usize mActorSpriteCount = 0;
    bool mHasCheckedSpritePoses = false;
    graphics::rhi::DeviceHandle mDevice;
    graphics::rhi::SurfaceHandle mSurface;
    graphics::rhi::Backend mSelectedBackend = graphics::rhi::Backend::Vulkan;
#if defined(LUDUS_WORLD_LIVE_GRAPH)
    foundation::BorrowedView<const char> mLiveGraphDirectory;
#endif
    FrameRenderer mFrameRenderer;
    /// Attached only in a hosted window; a detached recorder ignores every frame.
    graphics::rhi::HostedGpuRecorder mRecorder;
    /// Attached only in a hosted window; a detached bridge ignores every frame.
    graphics::rhi::HostedGraphicsCapture mCapture;
    bool mIsRendererReady = false;
    /// This frame's renderer update succeeded and its presentation runs after the WorldFrame scope.
    bool mIsPresentPending = false;
    /// This frame reached the renderer update, so it either presents or is marked unpresented.
    bool mHasReachedRender = false;
    /// This frame armed the hosted recorder and capture, which end after presentation.
    bool mIsRecordingFrame = false;
    platform::LoopPacing mPacing{platform::LoopPacingMode::Presentation};
    foundation::time::Timestamp mPresentReturn;
    foundation::time::Timestamp mFirstWorldActivation;
    foundation::time::Timestamp mFirstRendererReady;
    foundation::time::Duration mInitialLoadRequestDuration;
    uint64 mPresentedFrames = 0;
    uint64 mPacedPresentedFrames = 0;
    uint64 mInputFrame = 0;
    bool mHasDevice = false;
    bool mHadFocus = false;
    CameraMode mCameraMode = CameraMode::Fixed;
    RoomShot mRoomShot;
    AppState mState = AppState::Stopped;
};
} // namespace ludus::world_demo
