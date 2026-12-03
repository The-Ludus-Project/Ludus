#include "internal/host_session.h"
#include "internal/frame_presenter.h"

#include "internal/control_channel.h"
#include "internal/identity.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/strings/status.hpp>

#include <array>
#include <chrono>
#include <string>

namespace ludus::runtime::game_host
{
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_SESSION, "GameHost");
/// Control bytes read per frame; larger commands continue on later frames.
constexpr usize MAX_CONTROL_READ_BYTES = 4096;
constexpr int MAX_TERMINAL_FLUSH_ATTEMPTS = 100;
/// The process identifier fills the upper half of a session identity.
constexpr uint32 SESSION_PROCESS_SHIFT_BITS = 32;

using game_api::ByteSpan;
using game_api::ByteView;
using game_api::CheckpointHeader;
using game_api::CreateInfo;
using game_api::FrameInput;
using game_api::GameCandidate;
using game_api::GameInstance;
using game_api::RenderParams;
using game_api::Status;
using protocol::CommandStatus;
using protocol::EventKind;
using protocol::Message;
using protocol::ReloadPhase;

// Checkpoint body cap (design 8): 16 MiB.
constexpr usize kMaxCheckpointBody = static_cast<usize>(16) * 1024 * 1024;

// Thanks to Glenn Fowler, Landon Curt Noll and Phong Vo, "FNV Hash",
// "FNV-1a alternate algorithm" and "Parameters of the FNV-1/FNV-1a hash":
// https://www.isthe.com/chongo/tech/comp/fnv/ . Adopt the XOR/multiply sequence
// and published constants for a non-cryptographic hash; collisions remain possible.
// FNV-1a over the body for host-side envelope digest validation.
[[nodiscard]] uint64 Fnv1a(const ludus::foundation::uint8* data, usize size) noexcept
{
    uint64 hash = 0xCBF29CE484222325ULL;
    for (usize i = 0; i < size; ++i)
    {
        hash ^= data[i];
        hash *= 0x100000001B3ULL;
    }
    return hash;
}

// Validate the checkpoint envelope the module produced BEFORE trusting the body
// (design 8; review finding 6): bounded format version, non-zero schema, body
// length agreeing with what was written, and a matching digest. The host does
// not interpret the body (that is the module's schema) but it refuses to carry
// a self-inconsistent envelope across the boundary.
[[nodiscard]] bool
ValidateCheckpointEnvelope(const CheckpointHeader& header, const ludus::foundation::uint8* body, usize written) noexcept
{
    if (header.FormatVersion != 1 || header.SchemaVersion == 0)
    {
        return false;
    }
    if (header.BodyLength != written || written == 0 || written > kMaxCheckpointBody)
    {
        return false;
    }
    return Fnv1a(body, written) == header.BodyDigest;
}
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
    : ProjectId_(projectId), GameId_(gameId), mProjectEpoch(projectEpoch), ControlFd_(controlFd)
{
    mSessionId = static_cast<uint64>(std::chrono::steady_clock::now().time_since_epoch().count()) ^
                 (control_channel::GetCurrentProcessIdentifier() << SESSION_PROCESS_SHIFT_BITS);
    if (mSessionId == 0)
    {
        mSessionId = 1;
    }
    // Reserve so warm emission does not allocate. A failed reservation is not
    // fatal here: queueing retries growth and latches a channel failure.
    (void)mOutput.TryEnsureCapacity(protocol::kMaxPendingCommands + 2);
    (void)mResults.TryEnsureCapacity(protocol::kMaxRetainedResults);
    if (ControlFd_ >= 0 && control_channel::Open(ControlFd_) == false)
    {
        // An unusable inherited channel ends the session like a send failure would.
        LUDUS_LOG_ERROR(LOG_SESSION, "control channel could not be prepared for nonblocking use");
        ChannelFailed_ = true;
        mIsStopLatched = true;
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
    if (InstanceReady_ && mInstanceOrNull != nullptr && mActive.IsLoaded() && mIsQuiesced == false && ModuleHasReload())
    {
        mIsQuiesced = mActive.Table().Quiesce != nullptr && mActive.Table().Quiesce(mInstanceOrNull) == Status::Ok;
    }
    if ((InstanceReady_ && ModuleHasReload() && mIsQuiesced == false) || mServices.OutstandingWork() != 0)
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

void HostSession::Emit(const Message& message, bool priority) noexcept
{
    if (ControlFd_ < 0)
    {
        return;
    }
    Message event = message;
    event.SetHexId("epoch", mProjectEpoch);
    const std::string payload = event.Serialize();
    ludus::foundation::Array<ludus::foundation::uint8> frame;
    if (protocol::EncodeFrame(payload, frame) == false)
    {
        if (payload.size() <= protocol::kMaxControlFrameBytes)
        {
            latchOutputAllocationFailure(); // An in-bound frame failed to allocate.
        }
        return;
    }
    constexpr usize kTerminalReserve = 4096;
    const usize budget = protocol::kMaxCommandQueueBytes - (priority ? 0 : kTerminalReserve);
    const usize frameBudget = protocol::kMaxPendingCommands + (priority ? 2 : 0);
    if (mOutputBytes > budget || frame.GetSize() > budget - mOutputBytes || mOutput.GetSize() >= frameBudget)
    {
        // Never discard a partial frame or silently lose a mutation outcome.
        // Backpressure stops new mutations; Status/retained results reconcile.
        return;
    }
    const usize frameBytes = frame.GetSize();
    if (mOutput.TryAdd({std::move(frame), 0}) == false)
    {
        latchOutputAllocationFailure();
        return;
    }
    mOutputBytes += frameBytes;
    FlushOutput();
}

void HostSession::latchOutputAllocationFailure() noexcept
{
    // Dropping a whole event would silently lose an outcome; fail the channel
    // like a send error so the client observes the session end instead.
    LUDUS_LOG_ERROR(LOG_SESSION, "control-channel output allocation failed");
    ChannelFailed_ = true;
    mIsStopLatched = true;
}

void HostSession::FlushOutput() noexcept
{
    while (mOutput.IsEmpty() == false && ChannelFailed_ == false)
    {
        OutputFrame& frame = mOutput.GetFirst();
        usize sent = 0;
        const control_channel::TransferStatus status = control_channel::Send(ControlFd_,
                                                                             frame.Bytes.GetData() + frame.Offset,
                                                                             frame.Bytes.GetSize() - frame.Offset,
                                                                             sent);
        if (status == control_channel::TransferStatus::WouldBlock)
        {
            return;
        }
        if (status != control_channel::TransferStatus::Transferred)
        {
            ChannelFailed_ = true;
            mIsStopLatched = true;
            return;
        }
        frame.Offset += sent;
        mOutputBytes -= sent;
        if (frame.Offset == frame.Bytes.GetSize())
        {
            mOutput.RemoveAt(0);
        }
    }
}

void HostSession::EmitReloadPhase(ReloadPhase phase) noexcept
{
    Message m;
    m.SetString("event", protocol::EventKindName(EventKind::ReloadPhase));
    m.SetUint("protocol", protocol::kProtocolVersion);
    m.SetHexId("session", mSessionId);
    m.SetString("phase", protocol::ReloadPhaseName(phase));
    m.SetHexId("generation", mActiveGeneration);
    Emit(m);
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
    if (mShouldRetainPending && requestId == mPendingRequest)
    {
        mShouldRetainPending = false;
        if (mResults.TryAdd({requestId, std::move(mPendingPayload), m}) == false)
        {
            // A mutation outcome that cannot be retained cannot be reconciled.
            latchOutputAllocationFailure();
            return;
        }
    }
    Emit(m, mIsStopLatched);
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
    Emit(ready);
}

bool HostSession::PrepareInitialLoad(std::string_view path, uint64 generation, game_api::ByteView authored) noexcept
{
    if (ControlFd_ < 0 || mServices.IsValid() == false || generation == 0 || path.empty() ||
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
        InitialFailure_ = RunResult::IncompatibleModule;
        // A failed Create may still return an instance or own service memory.
        // Keep its code/table reachable until the session destructor destroys
        // it and proves allocation retirement, or pins both until process exit.
        mState = PlayState::Failed;
        return false;
    }

    mServices.Activate();
    InstanceReady_ = true;
    mState = PlayState::Running;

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
        Emit(mod);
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
    constexpr ludus::foundation::float64 TICKS_PER_SECOND = 60;
    constexpr ludus::foundation::float64 FIXED_DELTA_SECONDS = 1.0 / TICKS_PER_SECOND;
    FrameInput input = {};
    input.FrameIndex = mFrameIndex;
    input.DeltaSeconds = FIXED_DELTA_SECONDS;
    input.ElapsedSeconds = static_cast<ludus::foundation::float64>(mSimTicks) * FIXED_DELTA_SECONDS;
    input.Width = 800;
    input.Height = 600;
    if (mPresenterOrNull != nullptr)
    {
        mPresenterOrNull->FillInput(input);
    }
    // Paused==0 drives the module to advance one tick; the module advances on
    // input.Paused alone (a single Step while paused advances exactly one tick).
    input.Paused = shouldAdvance == true ? 0 : 1;

    RenderParams render = {};
    const game_api::Status status = mActive.Table().Update(mInstanceOrNull, &input, &render);
    if (status == game_api::Status::ScriptPaused &&
        game_api::HasCapability(mActive.Metadata().Capabilities, game_api::Capability::ScriptDebug))
    {
        mIsScriptPaused = true;
        return false; // Partial invocation: no simulation tick/frame/checkpoint advances.
    }
    if (status != game_api::Status::Ok)
    {
        // A module Update error is a host failure for this session, not a
        // silently ignored result (review finding 8). Latch Failed and stop.
        LUDUS_LOG_ERROR(LOG_SESSION, "module Update failed at frame {}: {}", mFrameIndex, static_cast<uint32>(status));
        mState = PlayState::Failed;
        mIsStopLatched = true;
        return false;
    }
    LastRender_ = render;
    ++mFrameIndex; // Ordinal of completed Update callbacks, including paused renders.
    if (shouldAdvance == true)
    {
        ++mSimTicks; // simulation ticks only advance when not paused
        mTiming.RecordTick();
    }
    mIsStepRequested = false;
    return true;
}

bool HostSession::PumpControl() noexcept
{
    FlushOutput();
    if (mIsStopLatched || ChannelFailed_)
    {
        return false;
    }
    if (ControlFd_ < 0)
    {
        return true;
    }
    std::array<ludus::foundation::uint8, MAX_CONTROL_READ_BYTES> buffer = {};
    usize received = 0;
    const control_channel::TransferStatus status =
        control_channel::Receive(ControlFd_, buffer.data(), buffer.size(), received);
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
        if (mIsStopLatched)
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
    if (mIsScriptPaused)
    {
        return CommandStatus::Busy;
    }
    if (mInstanceOrNull == nullptr || mActive.IsLoaded() == false ||
        (mState != PlayState::Running && mState != PlayState::Paused) || newGeneration <= mActiveGeneration)
    {
        return CommandStatus::InvalidRequest;
    }
    if (game_api::HasCapability(mActive.Metadata().Capabilities, game_api::Capability::Reload) == false)
    {
        return CommandStatus::RestartRequired;
    }

    if (mPresenterOrNull != nullptr)
    {
        mPresenterOrNull->ResetInput();
    }
    const PlayState priorState = mState;
    mState = PlayState::Reloading;

    // Phase 1 Validate: load B from a distinct immutable path and copy its
    // Query table. A keeps running on load/query failure (design 7).
    EmitReloadPhase(ReloadPhase::Validate);
    LoadedModule candidateModule;
    const LoadStatus loadStatus = LoadModule(newModulePath,
                                             newGeneration,
                                             CurrentHostIdentity(),
                                             CurrentAbiMajor(),
                                             CurrentAbiMinor(),
                                             candidateModule);
    if (loadStatus != LoadStatus::Ok)
    {
        mState = priorState;
        EmitReloadPhase(ReloadPhase::Rejected);
        return loadStatus == LoadStatus::IdentityRejected ? CommandStatus::IncompatibleModule
                                                          : CommandStatus::ReloadRejected;
    }
    if (game_api::HasCapability(candidateModule.Metadata().Capabilities, game_api::Capability::Reload) == false)
    {
        mState = priorState;
        EmitReloadPhase(ReloadPhase::Rejected);
        return CommandStatus::RestartRequired;
    }

    const bool wasPaused = (priorState == PlayState::Paused);

    // Recoverable rejection: discard the candidate module, restore A to its
    // EXACT prior pause state (do NOT resume a previously-paused A), re-emit the
    // phase and return the status. A keeps its instance/state/resources.
    auto reject = [&](CommandStatus status) -> CommandStatus {
        if (wasPaused == false)
        {
            mServices.Activate();
            // A was running: it was quiesced for the attempt, so resume it. A
            // Resume failure means A's liveness is uncertain -> restart.
            if (ModuleHasReload() && mActive.Table().Resume != nullptr &&
                mActive.Table().Resume(mInstanceOrNull) != Status::Ok)
            {
                mServices.GateWork();
                mIsQuiesced = false;
                mState = PlayState::CleanupUnknown;
                EmitReloadPhase(ReloadPhase::Rejected);
                return CommandStatus::RestartRequired;
            }
            mIsQuiesced = false;
            mState = PlayState::Running;
        }
        else
        {
            // A was already paused: leave it quiesced/paused, no Resume.
            mState = PlayState::Paused;
        }
        EmitReloadPhase(ReloadPhase::Rejected);
        return status;
    };

    // Phase 2 Quiesce: gate dispatch and pause A if it was running. A paused A
    // is already quiesced; do not double-quiesce.
    EmitReloadPhase(ReloadPhase::Quiesce);
    mServices.GateWork();
    if (wasPaused == false)
    {
        if (mActive.Table().Quiesce(mInstanceOrNull) != Status::Ok)
        {
            // Quiesce failed without mutating A: restore running state directly.
            mServices.Activate();
            mState = PlayState::Running;
            EmitReloadPhase(ReloadPhase::Rejected);
            return CommandStatus::ReloadRejected;
        }
    }
    if (mServices.OutstandingWork() != 0)
    {
        return reject(CommandStatus::Busy);
    }
    mIsQuiesced = true;

    // Phase 3 Snapshot: write A's read-only checkpoint into bounded host storage,
    // then validate the host envelope (format/schema/length/digest) before it is
    // trusted (design 8; review finding 6).
    EmitReloadPhase(ReloadPhase::Snapshot);
    usize bodySize = 0;
    if (mActive.Table().CheckpointSize == nullptr ||
        mActive.Table().CheckpointSize(mInstanceOrNull, &bodySize) != Status::Ok || bodySize == 0 ||
        bodySize > kMaxCheckpointBody)
    {
        return reject(CommandStatus::ReloadRejected);
    }
    ludus::foundation::Array<ludus::foundation::uint8> body;
    if (body.TryResize(bodySize) == false)
    {
        return reject(CommandStatus::ReloadRejected); // A keeps running unchanged.
    }
    CheckpointHeader header = {};
    ByteSpan span = {body.GetData(), body.GetSize()};
    usize written = 0;
    if (mActive.Table().WriteCheckpoint(mInstanceOrNull, &header, span, &written) != Status::Ok || written != bodySize)
    {
        return reject(CommandStatus::ReloadRejected);
    }
    if (ValidateCheckpointEnvelope(header, body.GetData(), written) == false || header.ProjectId != ProjectId_ ||
        header.GameId != GameId_ || header.ModuleBuildId != mActiveGeneration ||
        header.SchemaVersion != mActive.Metadata().CheckpointSchemaVersion)
    {
        return reject(CommandStatus::ReloadRejected);
    }

    // Phase 4 Stage: create and validate B from the checkpoint in a staging
    // context. Candidate B gets a staging-scoped service provider (its own
    // allocation ledger and resource generation), so staging cannot mutate A's
    // active resources (design 7; review finding 6). All fallible work happens
    // here, BEFORE commit. B is created paused.
    EmitReloadPhase(ReloadPhase::Stage);
    HostServiceProvider stagingServices;
    if (stagingServices.IsValid() == false)
    {
        return reject(CommandStatus::ReloadRejected);
    }
    if (stagingServices.CopyResourcesFrom(mServices) == false)
    {
        return reject(CommandStatus::ReloadRejected);
    }
    CreateInfo info = {};
    info.StructSize = static_cast<uint32>(sizeof(CreateInfo));
    info.Services = &stagingServices.Services();
    info.ProjectId = ProjectId_;
    info.GameId = GameId_;
    info.ModuleGeneration = newGeneration;
    GameCandidate* candidate = nullptr;
    auto discard = [&](CommandStatus status) -> CommandStatus {
        if (candidate != nullptr)
        {
            stagingServices.Retire();
            candidateModule.Table().DiscardCandidate(candidate);
            candidate = nullptr;
        }
        const CommandStatus result = reject(status);
        if (stagingServices.OutstandingAllocations() != 0 || stagingServices.OutstandingWork() != 0)
        {
            Retired_ = std::move(candidateModule);
            RetiredServices_ = std::move(stagingServices);
            Retired_.PinUntilProcessExit();
            RetiredServices_.PinUntilProcessExit();
            mState = PlayState::CleanupUnknown;
            return CommandStatus::RestartRequired;
        }
        return result;
    };
    ByteView bodyView = {body.data(), body.size()};
    const Status createStatus = candidateModule.Table().CreateCandidate(&info, &header, bodyView, &candidate);
    if (createStatus != Status::Ok || candidate == nullptr)
    {
        return discard(createStatus == Status::MigrationUnsupported ? CommandStatus::RestartRequired
                                                                    : CommandStatus::ReloadRejected);
    }
    if (candidateModule.Table().ValidateCandidate(candidate) != Status::Ok)
    {
        return discard(CommandStatus::ReloadRejected);
    }

    // Promote the candidate to B's live instance (still pre-commit from the
    // host's perspective: all fallible work is done, the host swap below is
    // allocation-free and non-failing). A CommitCandidate failure here is still
    // a recoverable rejection because nothing in the host has changed yet.
    GameInstance* newInstance = nullptr;
    if (candidateModule.Table().CommitCandidate(candidate, &newInstance) != Status::Ok || newInstance == nullptr)
    {
        return discard(CommandStatus::ReloadRejected);
    }

    // Phase 5 Commit: the allocation-free, non-failing host swap. From here on
    // there is no rollback; B is live. No user callback or allocation runs
    // inside the swap itself.
    EmitReloadPhase(ReloadPhase::Commit);
    GameInstance* oldInstance = mInstanceOrNull;
    Retired_ = std::move(mActive);
    RetiredServices_ = std::move(mServices);
    mInstanceOrNull = newInstance;
    mActive = std::move(candidateModule);
    mServices = std::move(stagingServices);
    mIsQuiesced = true;
    mActiveGeneration = newGeneration;
    ++mSchemaEpoch;
    resetFrameTiming();

    // Phase 6 Retire: destroy A with its own code in a retired context, then
    // release A's loader reference (only after its instance is destroyed and its
    // services drained). Uncertain retirement disables further reload.
    EmitReloadPhase(ReloadPhase::Retire);
    RetiredServices_.Retire();
    Retired_.Table().Destroy(oldInstance);
    if (RetiredServices_.OutstandingAllocations() != 0 || RetiredServices_.OutstandingWork() != 0)
    {
        // A left host allocations outstanding: residency is uncertain. Keep B
        // active but require restart rather than release code with live refs.
        mState = PlayState::CleanupUnknown;
        Retired_.PinUntilProcessExit();
        RetiredServices_.PinUntilProcessExit();
        EmitReloadPhase(ReloadPhase::Rejected);
        return CommandStatus::RestartRequired;
    }
    if (Retired_.Close() == false)
    {
        RetiredServices_.PinUntilProcessExit();
        // dlclose failed: the old image's residency is uncertain (design 8).
        mState = PlayState::CleanupUnknown;
        EmitReloadPhase(ReloadPhase::Rejected);
        return CommandStatus::RestartRequired;
    }

    // Resume B only if A was running before the reload (preserve prior pause).
    if (wasPaused)
    {
        mState = PlayState::Paused;
    }
    else
    {
        mServices.Activate();
        if (mActive.Table().Resume != nullptr && mActive.Table().Resume(mInstanceOrNull) != Status::Ok)
        {
            mServices.GateWork();
            mIsQuiesced = false;
            mState = PlayState::CleanupUnknown;
            return CommandStatus::RestartRequired;
        }
        mIsQuiesced = false;
        mState = PlayState::Running;
    }

    EmitReloadPhase(ReloadPhase::Done);
    return CommandStatus::Ok;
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
    return mActive.IsLoaded() && game_api::HasCapability(mActive.Metadata().Capabilities, game_api::Capability::Reload);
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

RunResult HostSession::RunLoop(uint64 maxFrames, FramePresenter* presenter) noexcept
{
    if (mState != PlayState::Running && mState != PlayState::Paused && mState != PlayState::Starting)
    {
        return RunResult::Internal;
    }
    mPresenterOrNull = presenter;
    RunResult result = RunResult::Ok;
    mPacing.Reset();
    mTiming.SetPacingInterval(mPacing.GetInterval());
    FrameClock_.Reset();
    for (;;)
    {
        // Pace before the frame reads its one timestamp; absolute targets keep
        // the rate when frame work varies (high-resolution-time.md, "Native
        // frame pacing"). No busy spin and no pause/reload catch-up.
        const platform::PaceResult pace = mPacing.Pace(PacingClock_);
        mTiming.Record(FrameClock_.Sample(ludus::foundation::time::Now()), pace);
        if ((presenter != nullptr && presenter->Poll() == false) || PumpControl() == false)
        {
            break;
        }
        if (presenter != nullptr)
        {
            // A minimized or occluded window lowers the frame rate from the next
            // frame on, and the change drops the schedule. Ticks still follow
            // frames: the editor's Pause remains the only pause.
            mPacing.SetVisible(presenter->IsWindowVisible());
            mTiming.SetPacingInterval(mPacing.GetInterval());
        }
        const uint64 maximumUpdates = maxFrames == 0 ? HOST_FAST_FORWARD_TICKS_PER_FRAME
                                                     : (mFrameIndex < maxFrames ? maxFrames - mFrameIndex : 0);
        stepFrame(maximumUpdates);
        if (mIsStopLatched)
        {
            break;
        }
        if (presenter != nullptr && mInstanceOrNull != nullptr)
        {
            const auto presentedBefore = presenter->PresentedFrames();
            result = presenter->Present(LastRender_);
            if (presentedBefore == 0 && presenter->PresentedFrames() == 1)
            {
                Message frame;
                frame.SetString("event", protocol::EventKindName(EventKind::FramePresented));
                frame.SetUint("protocol", protocol::kProtocolVersion);
                frame.SetHexId("session", mSessionId);
                frame.SetHexId("generation", mActiveGeneration);
                frame.SetUint("presented_frames", 1);
                Emit(frame);
            }
            if (result != RunResult::Ok)
            {
                mState = PlayState::Failed;
                break;
            }
        }
        if (maxFrames != 0 && mFrameIndex >= maxFrames)
        {
            break;
        }
    }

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
        Emit(ended, true);
    }
    // Bounded terminal flush; a client that never reads cannot hang Stop.
    for (int i = 0; i < MAX_TERMINAL_FLUSH_ATTEMPTS && mOutput.IsEmpty() == false && ChannelFailed_ == false; ++i)
    {
        FlushOutput();
        if (mOutput.IsEmpty() == false)
        {
            control_channel::WaitWritable(ControlFd_, 2);
        }
    }

    if (mState == PlayState::CleanupUnknown || mState == PlayState::Failed)
    {
        return result == RunResult::Ok ? RunResult::Internal : result;
    }
    mState = PlayState::Stopped;
    return result;
}
} // namespace ludus::runtime::game_host
