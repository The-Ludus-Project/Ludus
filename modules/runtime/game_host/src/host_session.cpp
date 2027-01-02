#include "internal/host_session.h"
#include "internal/frame_presenter.h"

#include "internal/control_channel.h"
#include "internal/control_replies.h"
#include "internal/identity.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/strings/status.hpp>
#include <ludus/foundation/time/time.hpp>

#include <array>
#include <string>

namespace ludus::runtime::game_host
{
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_SESSION, "GameHost");
/// Control bytes read per frame; larger commands continue on later frames.
constexpr usize MAX_CONTROL_READ_BYTES = 4096;
/// The process identifier fills the upper half of a session identity.
constexpr uint32 SESSION_PROCESS_SHIFT_BITS = 32;

using game_api::ByteSpan;
using game_api::ByteView;
using game_api::CheckpointHeader;
using game_api::CreateInfo;
using game_api::FrameInput;
using game_api::GameInstance;
using game_api::Status;
using protocol::CommandStatus;
using protocol::EventKind;
using protocol::Message;
using protocol::ReloadPhase;

} // namespace

std::string_view PlayStateName(PlayState state) noexcept
{
    switch (state)
    {
        case PlayState::Stopped:
            return "Stopped";
        case PlayState::Starting:
            return "Starting";
        case PlayState::Running:
            return "Running";
        case PlayState::Paused:
            return "Paused";
        case PlayState::Reloading:
            return "Reloading";
        case PlayState::Stopping:
            return "Stopping";
        case PlayState::Failed:
            return "Failed";
        case PlayState::CleanupUnknown:
            return "CleanupUnknown";
    }
    return "Unknown";
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
HostSession::HostSession(uint64 projectId, uint64 gameId, int32 controlFd, uint64 projectEpoch) noexcept
    : ProjectId_(projectId), GameId_(gameId), mProjectEpoch(projectEpoch),
      mReplies({ .Descriptor = controlFd, .ProjectEpoch = projectEpoch })
{
    mSessionId = ludus::foundation::time::NowTicks() ^
                 (control_channel::GetCurrentProcessIdentifier() << SESSION_PROCESS_SHIFT_BITS);
    if (mSessionId == 0)
    {
        mSessionId = 1;
    }
}

HostSession::~HostSession() noexcept
{
    (void)RetireActive();
}

bool HostSession::RetireActive() noexcept
{
    if (ActiveRetired_)
    {
        return mState != PlayState::CleanupUnknown;
    }
    ActiveRetired_ = true;
    mServices.GateWork();
    const bool shouldQuiesce = InstanceReady_ == true &&
                               (mActive.IsDynamic() == true ? ModuleHasReload() : mActive.Table().Quiesce != nullptr);
    if (shouldQuiesce == true && mInstanceOrNull != nullptr && mIsQuiesced == false)
    {
        mIsQuiesced = mActive.Table().Quiesce(mInstanceOrNull) == Status::Ok;
    }
    if ((shouldQuiesce == true && mIsQuiesced == false) || mServices.OutstandingWork() != 0)
    {
        // A worker may still use the instance and execute its module code.
        // Leave all three alive; process exit is the only safe recovery.
        mActive.PinUntilProcessExit();
        mServices.PinUntilProcessExit();
        mInstanceOrNull = nullptr;
        mState = PlayState::CleanupUnknown;
        return false;
    }
    mServices.Retire();
    if (mInstanceOrNull != nullptr && mActive.IsLoaded())
    {
        mActive.Table().Destroy(mInstanceOrNull);
        mInstanceOrNull = nullptr;
    }
    if (mServices.OutstandingAllocations() != 0 || mServices.OutstandingWork() != 0)
    {
        mActive.PinUntilProcessExit();
        mServices.PinUntilProcessExit();
        mState = PlayState::CleanupUnknown;
        return false;
    }
    if (mActive.Close() == false)
    {
        mServices.PinUntilProcessExit();
        mState = PlayState::CleanupUnknown;
        return false;
    }
    return true;
}

void HostSession::EmitReloadPhase(ReloadPhase phase) noexcept
{
    Message m;
    m.SetString("event", protocol::EventKindName(EventKind::ReloadPhase));
    m.SetUint("protocol", protocol::kProtocolVersion);
    m.SetHexId("session", mSessionId);
    m.SetString("phase", protocol::ReloadPhaseName(phase));
    m.SetHexId("generation", mActiveGeneration);
    mReplies.Emit(m);
}

void HostSession::EmitCommandResult(uint64 requestId, CommandStatus status, std::string_view message) noexcept
{
    Message m;
    m.SetString("event", protocol::EventKindName(EventKind::CommandResult));
    m.SetUint("protocol", protocol::kProtocolVersion);
    m.SetHexId("session", mSessionId);
    m.SetHexId("request", requestId);
    m.SetString("status", protocol::CommandStatusName(status));
    m.SetHexId("generation", mActiveGeneration);
    m.SetUint("schema_epoch", mSchemaEpoch);
    m.SetString("state", PlayStateName(mState));
    m.SetBool("fast_forward", mIsFastForwarding);
    if (message.empty() == false)
    {
        m.SetString("message", message);
    }
    mReplies.EmitResult(m, requestId, shouldStop());
}

void HostSession::EmitReady() noexcept
{
    if (ReadyEmitted_)
    {
        return;
    }
    ReadyEmitted_ = true;
    Message ready;
    ready.SetString("event", protocol::EventKindName(EventKind::SessionReady));
    ready.SetUint("protocol", protocol::kProtocolVersion);
    ready.SetHexId("session", mSessionId);
    ready.SetString("identity", CurrentHostIdentity());
    ready.SetUint("abi_major", CurrentAbiMajor());
    ready.SetUint("abi_minor", CurrentAbiMinor());
    ready.SetUint("fast_forward_multiplier", HOST_FAST_FORWARD_TICKS_PER_FRAME);
    mReplies.Emit(ready);
}

bool HostSession::PrepareInitialLoad(std::string_view path, uint64 generation, game_api::ByteView authored) noexcept
{
    if (mReplies.GetDescriptor() < 0 || mServices.IsValid() == false || generation == 0 || path.empty() ||
        mState != PlayState::Stopped)
    {
        return false;
    }
    if (mInitialPath.TryAssign(path) != ludus::foundation::StringStatus::Ok)
    {
        return false;
    }
    mInitialGeneration = generation;
    mInitialAuthored = authored; // Borrowed from RunMain for the entire Run call.
    mIsAwaitingLoad = true;
    mState = PlayState::Starting;
    EmitReady();
    return true;
}

bool HostSession::LoadInitial(std::string_view modulePath, uint64 generation, game_api::ByteView authored) noexcept
{
    if (mServices.IsValid() == false || generation == 0 || mInstanceOrNull != nullptr)
    {
        InitialFailure_ = RunResult::Internal;
        mState = PlayState::Failed;
        return false;
    }
    mState = PlayState::Starting;
    mActiveGeneration = generation;
    const LoadStatus loadStatus =
        LoadModule(modulePath, mActiveGeneration, CurrentHostIdentity(), CurrentAbiMajor(), CurrentAbiMinor(), mActive);
    if (loadStatus != LoadStatus::Ok)
    {
        LUDUS_LOG_ERROR(LOG_SESSION, "initial load rejected: {}", LoadStatusName(loadStatus));
        InitialFailure_ = loadStatus == LoadStatus::PathInvalid || loadStatus == LoadStatus::DlopenFailed
                              ? RunResult::ModuleLoadFailed
                              : RunResult::IncompatibleModule;
        mState = PlayState::Failed;
        return false;
    }

    return createInitial(authored);
}

bool HostSession::LoadStatic(StaticEntryFn entry, uint64 generation, game_api::ByteView authored) noexcept
{
    if (mReplies.GetDescriptor() >= 0 || mState != PlayState::Stopped || mServices.IsValid() == false ||
        generation == 0)
    {
        InitialFailure_ = RunResult::Internal;
        return false;
    }
    if (mActive.LoadStatic(entry, generation) == false)
    {
        InitialFailure_ = RunResult::IncompatibleModule;
        return false;
    }
    mActiveGeneration = generation;
    return createInitial(authored);
}

bool HostSession::createInitial(game_api::ByteView authored) noexcept
{
    CreateInfo info = {};
    info.StructSize = static_cast<uint32>(sizeof(CreateInfo));
    info.Services = &mServices.Services();
    info.ProjectId = ProjectId_;
    info.GameId = GameId_;
    info.ModuleGeneration = mActiveGeneration;
    info.AuthoredDocument = authored;
    const Status createStatus = mActive.Table().Create(&info, &mInstanceOrNull);
    if (createStatus != Status::Ok || mInstanceOrNull == nullptr)
    {
        LUDUS_LOG_ERROR(LOG_SESSION, "initial Create failed: {}", static_cast<uint32>(createStatus));
        InitialFailure_ = mActive.IsDynamic() == true ? RunResult::IncompatibleModule : RunResult::Internal;
        // A failed Create may still return an instance or own service memory.
        // Keep its code/table reachable until the session destructor destroys
        // it and proves allocation retirement, or pins both until process exit.
        mState = PlayState::Failed;
        return false;
    }

    mServices.Activate();
    InstanceReady_ = true;
    mState = PlayState::Running;

    if (mReplies.GetDescriptor() < 0)
    {
        return true;
    }

    // SessionReady then ModuleReady declare actual capabilities/build identity.
    EmitReady();
    {
        Message mod;
        mod.SetString("event", protocol::EventKindName(EventKind::ModuleReady));
        mod.SetUint("protocol", protocol::kProtocolVersion);
        mod.SetHexId("session", mSessionId);
        mod.SetHexId("generation", mActiveGeneration);
        mod.SetUint("capabilities", mActive.Metadata().Capabilities);
        mod.SetUint("property_schema", mActive.Metadata().PropertySchemaVersion);
        mod.SetUint("checkpoint_schema", mActive.Metadata().CheckpointSchemaVersion);
        mReplies.Emit(mod);
    }
    return true;
}

void HostSession::stepFrame(uint64 maximumUpdates) noexcept
{
    if (mIsScriptPaused == true || mInstanceOrNull == nullptr || mActive.IsLoaded() == false ||
        (mState != PlayState::Running && mState != PlayState::Paused))
    {
        return;
    }
    const bool shouldAdvance =
        mState == PlayState::Running || (mState == PlayState::Paused && mIsStepRequested == true);
    const uint64 batchSize =
        mState == PlayState::Running && mIsFastForwarding == true ? HOST_FAST_FORWARD_TICKS_PER_FRAME : 1;
    for (uint64 update = 0; update < batchSize && update < maximumUpdates; ++update)
    {
        if (updateGame(shouldAdvance) == false)
        {
            return;
        }
    }
}

bool HostSession::updateGame(bool shouldAdvance) noexcept
{
    FrameInput input = mFrames.MakeInput(shouldAdvance);
    if (mPresenterOrNull != nullptr)
    {
        mPresenterOrNull->FillInput(input);
    }
    const Status status = mFrames.Update(mActive.Table(), *mInstanceOrNull, input);
    if (status == game_api::Status::ScriptPaused &&
        game_api::HasCapability(mActive.Metadata().Capabilities, game_api::Capability::ScriptDebug))
    {
        mIsScriptPaused = true;
        mHasInterruptedTick = shouldAdvance;
        return false; // Partial invocation: no simulation tick/frame/checkpoint advances.
    }
    if (status != game_api::Status::Ok)
    {
        // A module Update error is a host failure for this session, not a
        // silently ignored result (review finding 8). Latch Failed and stop.
        LUDUS_LOG_ERROR(LOG_SESSION,
                        "module Update failed at frame {}: {}",
                        input.FrameIndex,
                        static_cast<uint32>(status));
        mState = PlayState::Failed;
        mIsStopLatched = true;
        return false;
    }
    if (shouldAdvance == true)
    {
        mTiming.RecordTick();
        if (mCommit.RunOrNull != nullptr && mCommit.RunOrNull(mCommit.ContextOrNull) == false)
        {
            LUDUS_LOG_ERROR(LOG_SESSION,
                            "World commit failed at frame {}. Check the project traversal log and restart Play.",
                            input.FrameIndex);
            mState = PlayState::Failed;
            mIsStopLatched = true;
            return false;
        }
    }
    mIsStepRequested = false;
    mHasInterruptedTick = false;
    return true;
}

bool HostSession::settleInterruptedTick() noexcept
{
    if (mState == PlayState::Running && mHasInterruptedTick == true)
    {
        stepFrame(1);
    }
    return mIsScriptPaused == false && mState != PlayState::Failed;
}

bool HostSession::PumpControl() noexcept
{
    mReplies.Flush();
    if (shouldStop() == true)
    {
        return false;
    }
    if (mReplies.GetDescriptor() < 0)
    {
        return true;
    }
    std::array<ludus::foundation::uint8, MAX_CONTROL_READ_BYTES> buffer = {};
    usize received = 0;
    const control_channel::TransferStatus status =
        control_channel::Receive(mReplies.GetDescriptor(), buffer.data(), buffer.size(), received);
    if (status == control_channel::TransferStatus::Closed)
    {
        // EOF cancels the session (design 10); it does not reconnect.
        LUDUS_LOG_INFO(LOG_SESSION, "control EOF: ending session");
        return false;
    }
    if (status == control_channel::TransferStatus::Transferred)
    {
        Reader_.Append(buffer.data(), received);
    }
    std::string payload;
    while (Reader_.Next(payload))
    {
        Message command;
        if (Message::Parse(payload, command) == false)
        {
            EmitCommandResult(0, CommandStatus::ProtocolError, "malformed frame");
            continue;
        }
        dispatch(command);
        if (shouldStop() == true)
        {
            return false;
        }
    }
    if (Reader_.Failed())
    {
        LUDUS_LOG_ERROR(LOG_SESSION, "control framing failure: ending session");
        return false;
    }
    return true;
}

CommandStatus HostSession::ReloadTo(std::string_view newModulePath, uint64 newGeneration) noexcept
{
    if (mIsScriptPaused == true)
    {
        return CommandStatus::Busy;
    }
    if (mInstanceOrNull == nullptr || mActive.IsLoaded() == false ||
        (mState != PlayState::Running && mState != PlayState::Paused) || newGeneration <= mActiveGeneration)
    {
        return CommandStatus::InvalidRequest;
    }
    if (ModuleHasReload() == false)
    {
        return CommandStatus::RestartRequired;
    }
    // The checkpoint must not carry a finished tick that the host has not counted.
    if (settleInterruptedTick() == false)
    {
        return mIsScriptPaused == true ? CommandStatus::Busy : CommandStatus::InvalidRequest;
    }

    if (mPresenterOrNull != nullptr)
    {
        mPresenterOrNull->ResetInput();
    }
    const PlayState priorState = mState;
    mState = PlayState::Reloading;

    const ReloadRequest request
    {
        .ModulePath = newModulePath,
        .ProjectId = ProjectId_,
        .GameId = GameId_,
        .ActiveGeneration = mActiveGeneration,
        .NewGeneration = newGeneration,
        .IsPaused = priorState == PlayState::Paused,
    };
    const ReloadObserver observer
    {
        .Context = this,
        .ReportPhase = [](void* context,
                          ReloadPhase phase) noexcept { static_cast<HostSession*>(context)->EmitReloadPhase(phase); },
        .PublishGeneration =
            [](void* context, uint64 generation) noexcept {
                HostSession& session = *static_cast<HostSession*>(context);
                session.mActiveGeneration = generation;
                // A's unsubmitted Ready snapshot is discarded at commit; submitted A frames finish their handoff.
                session.mWorld.RevokeModule(generation);
                ++session.mSchemaEpoch;
                session.resetFrameTiming();
            },
    };
    const ReloadOutcome outcome =
        mReloadTransaction.Execute(request, {mActive, mServices, mInstanceOrNull, mIsQuiesced}, observer);
    mState = outcome.IsCleanupUnknown == true ? PlayState::CleanupUnknown : priorState;
    return outcome.Status;
}

usize HostSession::CaptureCheckpoint(ludus::foundation::uint8* buffer, usize capacity) noexcept
{
    if (mIsScriptPaused)
    {
        return 0;
    }
    if (mInstanceOrNull == nullptr || mActive.IsLoaded() == false || mActive.Table().CheckpointSize == nullptr ||
        mActive.Table().WriteCheckpoint == nullptr || buffer == nullptr)
    {
        return 0;
    }
    usize bodySize = 0;
    if (mActive.Table().CheckpointSize(mInstanceOrNull, &bodySize) != Status::Ok || bodySize == 0 ||
        bodySize > capacity)
    {
        return 0;
    }
    CheckpointHeader header = {};
    ByteSpan span = {buffer, capacity};
    usize written = 0;
    if (mActive.Table().WriteCheckpoint(mInstanceOrNull, &header, span, &written) != Status::Ok || written != bodySize)
    {
        return 0;
    }
    return written;
}

void HostSession::resetFrameTiming() noexcept
{
    mPacing.Reset();
    FrameClock_.Reset();
}

bool HostSession::ModuleHasReload() const noexcept
{
    return mActive.IsDynamic() == true &&
           game_api::HasCapability(mActive.Metadata().Capabilities, game_api::Capability::Reload);
}

usize HostSession::ReadActiveProperties(ludus::foundation::uint8* buffer, usize capacity) noexcept
{
    if (mInstanceOrNull == nullptr || mActive.IsLoaded() == false || mActive.Table().ReadProperties == nullptr ||
        buffer == nullptr)
    {
        return 0;
    }
    ByteSpan span = {buffer, capacity};
    usize written = 0;
    if (mActive.Table().ReadProperties(mInstanceOrNull, span, &written) != Status::Ok)
    {
        return 0;
    }
    return written;
}

RunResult HostSession::StartWorld(game_api::ByteView preparedWorld) noexcept
{
    if (preparedWorld.Size == 0)
    {
        return RunResult::Ok;
    }
    if (preparedWorld.Data == nullptr)
    {
        return RunResult::BadArguments;
    }
    return mWorld.Start({preparedWorld.Data, preparedWorld.Size}, mSessionId);
}

RunResult HostSession::presentFrame(FramePresenter& inoutPresenter) noexcept
{
    const bool isWorldFrame =
        game_api::HasCapability(mActive.Metadata().Capabilities, game_api::Capability::WorldFrame) == true;
    if (mWorld.IsActive() == false || isWorldFrame == false)
    {
        return inoutPresenter.Present(mFrames.GetRender());
    }
    // Extraction reads the completed World of this iteration's updates. A full pool defers it, and the
    // loop keeps polling instead of waiting for a slot. A suspended script leaves part of a tick in the
    // instance, so nothing is extracted until a resumed Update completes; earlier snapshots still advance.
    if (mIsScriptPaused == false && (mState == PlayState::Running || mState == PlayState::Paused))
    {
        static_cast<void>(mWorld.Extract(mActive.Table(), *mInstanceOrNull, mActiveGeneration));
    }
    return mWorld.Present(&inoutPresenter);
}

RunResult HostSession::RunLoop(uint64 maxFrames, FramePresenter* presenterOrNull, WorldCommit commit) noexcept
{
    if (mState != PlayState::Running && mState != PlayState::Paused && mState != PlayState::Starting)
    {
        return RunResult::Internal;
    }
    mCommit = commit;
    mPresenterOrNull = presenterOrNull;
    RunResult result = RunResult::Ok;
    mPacing.Reset();
    mTiming.SetPacingInterval(mPacing.GetInterval());
    FrameClock_.Reset();
    // An AwaitLoad session has no dynamic module yet, but its budget is still gameplay updates.
    const bool shouldCountUpdates = mState == PlayState::Starting || mActive.IsDynamic() == true;
    uint64 iterations = 0;
    for (;;)
    {
        // Pace before the frame reads its one timestamp; absolute targets keep
        // the rate when frame work varies (high-resolution-time.md, "Native
        // frame pacing"). No busy spin and no pause/reload catch-up.
        const platform::PaceResult pace = mPacing.Pace(PacingClock_);
        mTiming.Record(FrameClock_.Sample(ludus::foundation::time::Now()), pace);
        if ((presenterOrNull != nullptr && presenterOrNull->Poll() == false) || PumpControl() == false)
        {
            break;
        }
        if (presenterOrNull != nullptr)
        {
            // A minimized or occluded window lowers the frame rate from the next
            // frame on. The change drops the pacing schedule, while the play
            // state controls whether gameplay advances.
            mPacing.SetVisible(presenterOrNull->IsWindowVisible());
            mTiming.SetPacingInterval(mPacing.GetInterval());
        }
        const uint64 completedUpdates = mFrames.GetCompletedUpdates();
        const uint64 maximumUpdates = maxFrames == 0
                                          ? HOST_FAST_FORWARD_TICKS_PER_FRAME
                                          : (completedUpdates < maxFrames ? maxFrames - completedUpdates : 0);
        stepFrame(maximumUpdates);
        if (shouldStop() == true)
        {
            break;
        }
        if (presenterOrNull != nullptr && mInstanceOrNull != nullptr)
        {
            const uint64 presentedBefore = presenterOrNull->PresentedFrames();
            result = presentFrame(*presenterOrNull);
            if (presentedBefore == 0 && presenterOrNull->PresentedFrames() == 1)
            {
                Message frame;
                frame.SetString("event", protocol::EventKindName(EventKind::FramePresented));
                frame.SetUint("protocol", protocol::kProtocolVersion);
                frame.SetHexId("session", mSessionId);
                frame.SetHexId("generation", mActiveGeneration);
                frame.SetUint("presented_frames", 1);
                mReplies.Emit(frame);
            }
            if (result != RunResult::Ok)
            {
                mState = PlayState::Failed;
                break;
            }
        }
        // A standalone static player can remain suspended without a debugger
        // channel. An explicit frame budget still ends that run.
        ++iterations;
        const uint64 frames = shouldCountUpdates == true ? mFrames.GetCompletedUpdates() : iterations;
        if (maxFrames != 0 && frames >= maxFrames)
        {
            break;
        }
    }

    // Stop: close admission, discard unsubmitted snapshots and drain submitted ones before the device goes.
    if (mWorld.Stop(presenterOrNull) == false)
    {
        LUDUS_LOG_ERROR(LOG_SESSION, "World submissions outlived Stop; their storage stays owned until exit");
    }
    mCommit = {};
    mPresenterOrNull = nullptr;
    // Stop: retire the instance before releasing the loader reference.
    if (RetireActive() == false)
    {
        LUDUS_LOG_ERROR(LOG_SESSION, "module retirement uncertain; process restart required");
    }
    if (mState != PlayState::CleanupUnknown && mState != PlayState::Failed)
    {
        mState = PlayState::Stopped;
    }

    {
        Message ended;
        ended.SetString("event", protocol::EventKindName(EventKind::SessionEnded));
        ended.SetUint("protocol", protocol::kProtocolVersion);
        ended.SetHexId("session", mSessionId);
        ended.SetString("state", PlayStateName(mState));
        mReplies.Emit(ended, true);
    }
    mReplies.FlushTerminal();

    if (mState == PlayState::CleanupUnknown || mState == PlayState::Failed)
    {
        return result == RunResult::Ok ? RunResult::Internal : result;
    }
    mState = PlayState::Stopped;
    return result;
}
} // namespace ludus::runtime::game_host
