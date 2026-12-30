#pragma once

// Private host session: owns the loaded gameplay module, its instance, the host
// services, the control-channel framing and the per-frame command dispatch
// (project-live-reload design 3/4/7/10). One session per host process. Gameplay
// callbacks run on the host thread; the control fd is polled non-blocking each
// frame and validated commands are dispatched at the frame boundary.
//
// This owner serializes reload against live property/asset edits, pause and step.
// Stop supersedes queued work.

#include "internal/control_replies.h"
#include "internal/game_frame.h"
#include "internal/host_services.h"
#include "internal/module_loader.h"
#include "internal/protocol_codec.h"
#include "internal/reload_transaction.h"
#include "internal/timing_telemetry.h"
#include "internal/world_presentation.h"

#include <ludus/runtime/game_api/api.h>
#include <ludus/runtime/game_host/host.h>
#include <ludus/runtime/game_host/protocol.h>

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <ludus/foundation/strings/string.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/platform/frame_pacing.h>

#include <string_view>

namespace ludus::runtime::game_host
{
namespace tests
{
struct HostedFrameTraceAccess;
} // namespace tests

using ludus::foundation::int32;
using ludus::foundation::uint64;
using ludus::foundation::usize;

// PlayState mirrored from design section 4. The host owns transitions.
enum class PlayState : ludus::foundation::uint8
{
    Stopped = 0,
    Starting = 1,
    Running = 2,
    Paused = 3,
    Reloading = 4,
    Stopping = 5,
    Failed = 6,
    CleanupUnknown = 7
};

class FramePresenter;

/// Largest frame interval the host's diagnostic frame clock accepts: the frame-update 250 ms clamp.
inline constexpr uint64 HOST_MAXIMUM_FRAME_DELTA_NANOSECONDS = 250'000'000;
/// Fixed simulation ticks run per presentation iteration at the debug fast-forward rate.
inline constexpr uint32 HOST_FAST_FORWARD_TICKS_PER_FRAME = 4;

[[nodiscard]] std::string_view PlayStateName(PlayState state) noexcept;

class HostSession final
{
public:
    // projectId/gameId/controlFd are a fixed construction signature.
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    HostSession(uint64 projectId, uint64 gameId, int32 controlFd, uint64 projectEpoch = 1) noexcept;
    ~HostSession() noexcept;

    HostSession(const HostSession&) = delete;
    HostSession& operator=(const HostSession&) = delete;

    // Load the initial generation from an absolute leased path. Emits
    // ModuleReady on success. Returns false and sets Failed on rejection.
    [[nodiscard]] bool
    LoadInitial(std::string_view modulePath, uint64 generation = 1, game_api::ByteView authored = {}) noexcept;
    [[nodiscard]] bool
    PrepareInitialLoad(std::string_view path, uint64 generation, game_api::ByteView authored) noexcept;

    // Bind the executable's function table without a loader handle or control channel.
    [[nodiscard]] bool LoadStatic(StaticEntryFn entry, uint64 generation, game_api::ByteView authored) noexcept;

    // Decode the prepared World and reserve its snapshot slots before the module's Create. Empty bytes leave
    // World presentation off, so a WorldFrame module presents its clear colour.
    [[nodiscard]] RunResult StartWorld(game_api::ByteView preparedWorld) noexcept;
    [[nodiscard]] const WorldPresentation& GetWorld() const noexcept
    {
        return mWorld;
    }

    // Run the frame loop until Stop (or maxFrames, 0 = unbounded). Polls the
    // control channel each frame, dispatches validated commands at the boundary,
    // advances the active instance, and emits events. Returns the terminal
    // RunResult.
    [[nodiscard]] RunResult
    RunLoop(uint64 maxFrames, FramePresenter* presenterOrNull = nullptr, WorldCommit commit = {}) noexcept;

    [[nodiscard]] PlayState State() const noexcept
    {
        return mState;
    }

    [[nodiscard]] RunResult InitialFailure() const noexcept
    {
        return InitialFailure_;
    }

    [[nodiscard]] uint64 ActiveGeneration() const noexcept
    {
        return mActiveGeneration;
    }

    [[nodiscard]] uint64 OutstandingHostAllocations() const noexcept
    {
        return mServices.OutstandingAllocations();
    }

    [[nodiscard]] uint64 OutstandingWorkLeases() const noexcept
    {
        return mServices.OutstandingWork();
    }

    // Advance the active instance one frame (deterministic test driver). No I/O.
    void AdvanceOneFrame() noexcept
    {
        stepFrame();
    }

    // Read the active instance's live property values into a caller buffer for
    // state-equality checks. Returns bytes written, or 0 on failure.
    [[nodiscard]] usize ReadActiveProperties(ludus::foundation::uint8* buffer, usize capacity) noexcept;

    // Capture the active instance's full checkpoint body into a caller buffer
    // for EXACT supported-state comparison (position/velocity/RNG/time/etc).
    // Returns bytes written, or 0 on failure. Test driver only.
    [[nodiscard]] usize CaptureCheckpoint(ludus::foundation::uint8* buffer, usize capacity) noexcept;

    // Simulation ticks advanced so far (advances only when not paused).
    [[nodiscard]] uint64 SimTicks() const noexcept
    {
        return mFrames.GetSimulationTicks();
    }

    // Reload the active module to a new generation at a frame boundary. Keeps A
    // alive until B validates; recoverable rejection resumes A unchanged
    // (design 7). Returns the command status.
    [[nodiscard]] protocol::CommandStatus ReloadTo(std::string_view newModulePath, uint64 newGeneration) noexcept;

private:
    friend struct tests::HostedFrameTraceAccess;
    [[nodiscard]] LUDUS_INLINE bool shouldStop() const noexcept
    {
        return mIsStopLatched == true || mReplies.HasFailed() == true;
    }
    void EmitReloadPhase(protocol::ReloadPhase phase) noexcept;
    void EmitCommandResult(uint64 requestId, protocol::CommandStatus status, std::string_view message) noexcept;
    void EmitReady() noexcept;

    // Poll + dispatch any pending control commands. Returns false to stop.
    [[nodiscard]] bool PumpControl() noexcept;
    void dispatch(const protocol::Message& message) noexcept;
    [[nodiscard]] bool admitRetainedMutation(const protocol::Message& command, uint64 requestId) noexcept;
    void acknowledgeResult(const protocol::Message& command, uint64 requestId) noexcept;
    void handleStop(uint64 requestId) noexcept;
    void handleLoad(const protocol::Message& command, uint64 requestId) noexcept;
    void handleHello(const protocol::Message& command, uint64 requestId) noexcept;
    void handleStatus(const protocol::Message& command, uint64 requestId) noexcept;
    void authorizeDebugger(const protocol::Message& command, uint64 requestId) noexcept;
    void handleScriptDebug(const protocol::Message& command, uint64 requestId) noexcept;
    void handleReloadAsset(const protocol::Message& command, uint64 requestId) noexcept;
    void handleSetFastForward(const protocol::Message& command, uint64 requestId) noexcept;
    void handlePause(uint64 requestId) noexcept;
    void handleResume(uint64 requestId) noexcept;
    void handleStep(uint64 requestId) noexcept;
    void handleReload(const protocol::Message& command, uint64 requestId) noexcept;
    void handleReadProperties(uint64 requestId) noexcept;
    void handleApplyEdits(const protocol::Message& command, uint64 requestId) noexcept;
    [[nodiscard]] protocol::CommandStatus PublishProperties(uint64 requestId) noexcept;
    [[nodiscard]] protocol::CommandStatus ApplyPropertyEdits(const protocol::Message& command) noexcept;

    // Run the active instance's bounded batch of fixed updates for one presentation iteration.
    void stepFrame(uint64 maximumUpdates = HOST_FAST_FORWARD_TICKS_PER_FRAME) noexcept;
    // Present one frame: the World path for a WorldFrame module with prepared content, otherwise the clear colour.
    [[nodiscard]] RunResult presentFrame(FramePresenter& inoutPresenter) noexcept;
    [[nodiscard]] bool updateGame(bool shouldAdvance) noexcept;
    // Running only: account for an interrupted tick that the script debugger has finished, before a command
    // pauses or replaces the module. Returns false when that Update suspended again or failed.
    [[nodiscard]] bool settleInterruptedTick() noexcept;
    [[nodiscard]] bool createInitial(game_api::ByteView authored) noexcept;

    // Whether the active module advertises the Reload capability (gates calls to
    // the optional Quiesce/Resume/checkpoint/candidate callbacks).
    [[nodiscard]] bool ModuleHasReload() const noexcept;
    [[nodiscard]] bool RetireActive() noexcept;
    // Drop the frame-clock baseline and pacing schedule after session replacement.
    void resetFrameTiming() noexcept;

    WorldCommit mCommit;
    FramePresenter* mPresenterOrNull = nullptr;
    uint64 ProjectId_ = 0;
    uint64 GameId_ = 0;
    uint64 mProjectEpoch = 1;

    PlayState mState = PlayState::Stopped;
    RunResult InitialFailure_ = RunResult::IncompatibleModule;
    bool mIsStopLatched = false;
    bool ActiveRetired_ = false;
    bool InstanceReady_ = false;
    bool mIsQuiesced = false;
    bool mIsStepRequested = false;
    bool mIsScriptPaused = false;
    // An advancing Update suspended, and no later Update has accounted for its tick.
    bool mHasInterruptedTick = false;
    bool mIsFastForwarding = false;
    bool ReadyEmitted_ = false;
    bool mHasReceivedHello = false;
    bool mIsAwaitingLoad = false;
    ludus::foundation::String mInitialPath;
    uint64 mInitialGeneration = 0;
    game_api::ByteView mInitialAuthored;
    game_api::GameFrameSequence mFrames;
    // Frame timing (docs/architecture/high-resolution-time.md, "Runtime timing
    // telemetry"): RunLoop paces each frame start, at the hidden rate while the
    // presenter's window cannot be seen, samples one timestamp per frame and
    // reports the aggregate on Status. The fixed update batch is independent
    // of the diagnostic clock samples.
    platform::LoopPacing mPacing{platform::LoopPacingMode::FixedInterval};
    platform::PacingClock PacingClock_ = platform::GetSystemPacingClock();
    ludus::foundation::time::FrameClock FrameClock_{
        ludus::foundation::time::Duration{HOST_MAXIMUM_FRAME_DELTA_NANOSECONDS}};
    TimingTelemetry mTiming;
    uint64 mSessionId = 1;
    uint64 mActiveGeneration = 0;
    uint64 mSchemaEpoch = 0;

    LoadedModule mActive;
    HostServiceProvider mServices;
    ReloadTransaction mReloadTransaction;
    WorldPresentation mWorld;
    game_api::GameInstance* mInstanceOrNull = nullptr;

    protocol::FrameReader Reader_;
    control_channel::ControlReplies mReplies;
};
} // namespace ludus::runtime::game_host
