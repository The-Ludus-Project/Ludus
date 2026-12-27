#include "internal/host_session.h"

#include "internal/control_replies.h"
#include "internal/frame_presenter.h"
#include "internal/identity.h"
#include "internal/protocol_codec.h"
#include "internal/timing_telemetry.h"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/runtime/game_api/api.h>
#include <ludus/runtime/game_api/frame_clear.h>
#include <ludus/runtime/game_host/protocol.h>

#include <string_view>

#if LUDUS_TARGET_OS == LUDUS_OS_LINUX
#    include <sys/prctl.h>
#    include <sys/types.h>
#endif

namespace ludus::runtime::game_host
{
namespace
{
using control_channel::MutationAdmission;
using game_api::Status;
using ludus::foundation::StaticArray;
using ludus::foundation::uint8;
using protocol::CommandAdmission;
using protocol::CommandKind;
using protocol::CommandStatus;
using protocol::DecodedCommand;
using protocol::EventKind;
using protocol::Message;

// Both sides of the script debugger exchange accept at most this many UTF-8 bytes.
constexpr usize MAX_SCRIPT_DEBUG_PAYLOAD_BYTES = 4096;
constexpr uint64 SCRIPT_DEBUG_EXTENSION_VERSION = 1;
constexpr uint8 HEXADECIMAL_BASE = 16;
constexpr uint8 HEXADECIMAL_LETTER_OFFSET = 10;
/// Status record of a session that presents a World (ADR 0028).
constexpr std::string_view WORLD_RECORD_KEY = "world";

const char* GetRejectionName(const WorldRejection& rejection) noexcept
{
    switch (rejection.Source)
    {
        case WorldRejectionSource::None:
            return "none";
        case WorldRejectionSource::Writer:
            return rejection.Limit == RenderFrameLimitKind::None ? "writer" : GetRenderFrameLimitName(rejection.Limit);
        case WorldRejectionSource::Admission:
            return GetFrameRejectionName(rejection.Reason);
    }
    return "unknown";
}

/// Copy the World presentation identities, occupancy and counters into a Status record: the active module
/// generation is the reply's own field, the last accepted drawable and the last presented frame are here.
void WriteWorldRecord(const WorldPresentation& world, Message& outRecord)
{
    const RenderFramePool& pool = world.GetPool();
    const RenderFrameOccupancy occupancy = pool.GetOccupancy();
    const WorldPresentationCounters& counters = world.GetCounters();
    const RenderFrameIdentity& accepted = pool.GetLastAccepted();
    const RenderFramePresented& presented = pool.GetLastPresented();
    const WorldRejection& rejection = world.GetLastRejection();
    outRecord.SetUint("slots", occupancy.Slots);
    outRecord.SetUint("peak_slots", pool.GetPeakOccupancy().Slots);
    outRecord.SetUint("lease_sets", occupancy.LeaseSets);
    outRecord.SetUint("payload_bytes", occupancy.PayloadBytes);
    outRecord.SetUint("deferrals", pool.GetDeferredCount());
    outRecord.SetString("deferral", GetRenderFrameDeferralName(pool.GetLastDeferral()));
    outRecord.SetUint("attempts", counters.Attempts);
    outRecord.SetUint("accepted", counters.Accepted);
    outRecord.SetUint("rejected", counters.Rejected);
    outRecord.SetUint("submitted", counters.Submitted);
    outRecord.SetUint("discarded", counters.Discarded);
    outRecord.SetUint("completed", counters.Completed);
    outRecord.SetUint("presented", counters.Presented);
    outRecord.SetUint("returned", counters.Returned);
    outRecord.SetUint("unshown", counters.Unshown);
    outRecord.SetUint("late", counters.Late);
    outRecord.SetUint("frame_errors", counters.FrameErrors);
    outRecord.SetHexId("accepted_generation", accepted.ModuleGeneration);
    outRecord.SetUint("accepted_sequence", accepted.Sequence);
    outRecord.SetHexId("presented_generation", presented.IsValid == true ? presented.Snapshot.ModuleGeneration : 0);
    outRecord.SetUint("presented_sequence", presented.IsValid == true ? presented.Snapshot.Sequence : 0);
    outRecord.SetUint("presented_frame", presented.IsValid == true ? presented.Frame.FrameSequence : 0);
    outRecord.SetString("rejection", GetRejectionName(rejection));
    outRecord.SetHexId("rejection_generation", rejection.Identity.ModuleGeneration);
    outRecord.SetUint("rejection_sequence", rejection.Identity.Sequence);
    outRecord.SetUint("rejection_requested", rejection.Requested);
    outRecord.SetUint("rejection_allowed", rejection.Allowed);
    outRecord.SetUint("rejection_key", rejection.ResourceKey);
}
} // namespace

void HostSession::dispatch(const Message& message) noexcept
{
    const DecodedCommand command = protocol::DecodeCommand(message, mSessionId, mProjectEpoch);
    const uint64 requestId = command.RequestId;
    if (command.Status != CommandStatus::ProtocolError)
    {
        mReplies.ResetPendingResult();
    }
    if (command.Status != CommandStatus::Ok)
    {
        EmitCommandResult(requestId, command.Status, command.Error);
        return;
    }
    if (command.Admission == CommandAdmission::RetainedMutation && admitRetainedMutation(message, requestId) == false)
    {
        return;
    }
    if (command.Admission != CommandAdmission::Unconditional)
    {
        uint64 expectedGeneration = 0;
        if (message.GetHexId("expected_generation", expectedGeneration) == false ||
            expectedGeneration != mActiveGeneration)
        {
            EmitCommandResult(requestId, CommandStatus::SchemaChanged, "module generation changed; refresh values");
            return;
        }
        if (mIsScriptPaused == true && command.Kind != CommandKind::ScriptDebug &&
            command.Kind != CommandKind::AuthorizeDebugger)
        {
            EmitCommandResult(requestId, CommandStatus::Busy, "partial script tick; use script-debug resume or Stop");
            return;
        }
    }
    switch (command.Kind)
    {
        case CommandKind::Ack:
            acknowledgeResult(message, requestId);
            return;
        case CommandKind::Stop:
            handleStop(requestId);
            return;
        case CommandKind::Load:
            handleLoad(message, requestId);
            return;
        case CommandKind::Hello:
            handleHello(message, requestId);
            return;
        case CommandKind::Status:
            handleStatus(message, requestId);
            return;
        case CommandKind::AuthorizeDebugger:
            authorizeDebugger(message, requestId);
            return;
        case CommandKind::ScriptDebug:
            handleScriptDebug(message, requestId);
            return;
        case CommandKind::ReloadAsset:
            handleReloadAsset(message, requestId);
            return;
        case CommandKind::SetFastForward:
            handleSetFastForward(message, requestId);
            return;
        case CommandKind::Pause:
            handlePause(requestId);
            return;
        case CommandKind::Resume:
            handleResume(requestId);
            return;
        case CommandKind::Step:
            handleStep(requestId);
            return;
        case CommandKind::Reload:
            handleReload(message, requestId);
            return;
        case CommandKind::ReadProperties:
            handleReadProperties(requestId);
            return;
        case CommandKind::ApplyEdits:
            handleApplyEdits(message, requestId);
            return;
    }
}

bool HostSession::admitRetainedMutation(const Message& command, uint64 requestId) noexcept
{
    if (mState == PlayState::CleanupUnknown || mState == PlayState::Failed)
    {
        EmitCommandResult(requestId, CommandStatus::RestartRequired, "retirement is uncertain; restart the host");
        return false;
    }
    switch (mReplies.AdmitMutation(command, requestId))
    {
        case MutationAdmission::Accepted:
            return true;
        case MutationAdmission::Replayed:
        case MutationAdmission::ChannelFailed:
            return false;
        case MutationAdmission::PayloadMismatch:
            EmitCommandResult(requestId, CommandStatus::InvalidRequest, "request id payload mismatch");
            return false;
        case MutationAdmission::OutcomeExpired:
            EmitCommandResult(requestId,
                              CommandStatus::InvalidRequest,
                              "outcome no longer retained; reconcile with Status");
            return false;
        case MutationAdmission::Busy:
            EmitCommandResult(requestId, CommandStatus::Busy, "acknowledge results or drain output before mutation");
            return false;
    }
    return false;
}

void HostSession::acknowledgeResult(const Message& command, uint64 requestId) noexcept
{
    uint64 acknowledged = 0;
    if (command.GetHexId("acknowledge", acknowledged) == false)
    {
        EmitCommandResult(requestId, CommandStatus::InvalidRequest, "missing acknowledge id");
        return;
    }
    mReplies.Acknowledge(acknowledged);
    EmitCommandResult(requestId, CommandStatus::Ok, "acknowledged");
}

void HostSession::handleStop(uint64 requestId) noexcept
{
    mIsStopLatched = true;
    if (mState != PlayState::CleanupUnknown && mState != PlayState::Failed)
    {
        mState = PlayState::Stopping;
    }
    EmitCommandResult(requestId, CommandStatus::Ok, "stopping");
}

void HostSession::handleLoad(const Message& command, uint64 requestId) noexcept
{
    uint64 generation = 0;
    if (mIsAwaitingLoad == false || mHasReceivedHello == false || mState != PlayState::Starting ||
        command.GetHexId("generation", generation) == false || generation != mInitialGeneration)
    {
        EmitCommandResult(requestId,
                          CommandStatus::InvalidRequest,
                          "Hello and the selected initial generation are required");
        return;
    }
    mIsAwaitingLoad = false; // No retry may create a second instance.
    if (LoadInitial(mInitialPath.GetView(), mInitialGeneration, mInitialAuthored) == false)
    {
        mIsStopLatched = true;
        EmitCommandResult(requestId, CommandStatus::IncompatibleModule, "initial load failed");
    }
    else
    {
        EmitCommandResult(requestId, CommandStatus::Ok, "initial generation loaded");
    }
}

void HostSession::handleHello(const Message& command, uint64 requestId) noexcept
{
    mHasReceivedHello = true;
    handleStatus(command, requestId);
}

void HostSession::handleStatus(const Message& command, uint64 requestId) noexcept
{
    Message result;
    result.SetString("event", protocol::EventKindName(EventKind::CommandResult));
    result.SetUint("protocol", protocol::kProtocolVersion);
    result.SetHexId("session", mSessionId);
    result.SetHexId("request", requestId);
    result.SetString("status", protocol::CommandStatusName(CommandStatus::Ok));
    result.SetHexId("generation", mActiveGeneration);
    result.SetUint("schema_epoch", mSchemaEpoch);
    result.SetString("state", PlayStateName(mState));
    result.SetUint("sim_ticks", mFrames.GetSimulationTicks());
    result.SetBool("script_paused", mIsScriptPaused);
    result.SetBool("fast_forward", mIsFastForwarding);
    result.SetUint("frame_index", mFrames.GetCompletedUpdates());
    result.SetUint("presented_frames", mPresenterOrNull == nullptr ? 0 : mPresenterOrNull->PresentedFrames());
    result.SetBool("windowed", mPresenterOrNull != nullptr && mPresenterOrNull->Windowed());
    result.SetHexId("clear_asset_generation",
                    mPresenterOrNull == nullptr ? 0 : mPresenterOrNull->ClearConfigurationGeneration());
    result.SetUint("work_leases", mServices.OutstandingWork());
    result.SetUint("host_allocations", mServices.OutstandingAllocations());
    result.SetUint("retained_results", mReplies.GetRetainedCount());
    result.SetString("identity", CurrentHostIdentity());
    result.SetUint("capabilities", mActive.Metadata().Capabilities);
    result.SetUint("schema_version", mActive.Metadata().PropertySchemaVersion);
    // Runtime-computed intervals and counts only; the editor never compares clocks.
    Message timing;
    WriteTimingRecord(mTiming.GetReport(), timing);
    result.SetRecords(TIMING_RECORD_KEY, {&timing, 1});
    if (mWorld.IsActive() == true)
    {
        Message world;
        WriteWorldRecord(mWorld, world);
        result.SetRecords(WORLD_RECORD_KEY, {&world, 1});
    }
    uint64 reconcile = 0;
    if (command.Has("reconcile") == true)
    {
        if (command.GetHexId("reconcile", reconcile) == false)
        {
            EmitCommandResult(requestId, CommandStatus::InvalidRequest, "invalid reconciliation id");
            return;
        }
        mReplies.WriteReconciliation(reconcile, result);
    }
    mReplies.WriteLastResult(result);
    mReplies.Emit(result);
}

void HostSession::authorizeDebugger(const Message& command, uint64 requestId) noexcept
{
#if LUDUS_TARGET_OS == LUDUS_OS_LINUX
    uint64 wirePid = 0;
    pid_t debuggerPid = 0;
    if (command.GetUint("debugger_pid", wirePid) == false ||
        ludus::foundation::TryIntegerCast(wirePid, debuggerPid) == false)
    {
        EmitCommandResult(requestId, CommandStatus::InvalidRequest, "invalid debugger PID");
        return;
    }
    // PR_SET_PTRACER affects only this GameHost. With zero the ordinary Linux
    // ancestry check applies again. Never authorize all tracers.
    if (prctl(PR_SET_PTRACER, static_cast<unsigned long>(debuggerPid), 0UL, 0UL, 0UL) != 0)
    {
        EmitCommandResult(requestId, CommandStatus::InvalidRequest, "Linux declined the requested debugger PID");
        return;
    }
    EmitCommandResult(requestId, CommandStatus::Ok, {});
#else
    static_cast<void>(command);
    EmitCommandResult(requestId, CommandStatus::InvalidRequest, "debugger authorization is available on Linux");
#endif
}

void HostSession::handleScriptDebug(const Message& command, uint64 requestId) noexcept
{
    uint64 extension = 0;
    std::string_view payload;
    // Under Editor Pause the debugger only finishes a suspended script; it does not start new work.
    const bool isDebuggerAvailable =
        mState == PlayState::Running || (mState == PlayState::Paused && mIsScriptPaused == true);
    if (isDebuggerAvailable == false || command.GetUint("extension", extension) == false ||
        extension != SCRIPT_DEBUG_EXTENSION_VERSION || command.GetStringView("payload", payload) == false ||
        payload.empty() == true || payload.size() > MAX_SCRIPT_DEBUG_PAYLOAD_BYTES ||
        protocol::ValidUtf8(payload) == false ||
        game_api::HasCapability(mActive.Metadata().Capabilities, game_api::Capability::ScriptDebug) == false)
    {
        EmitCommandResult(requestId,
                          CommandStatus::InvalidRequest,
                          "script-debug capability/extension/payload unavailable");
        return;
    }
    StaticArray<uint8, MAX_SCRIPT_DEBUG_PAYLOAD_BYTES> output{};
    usize written = 0;
    uint32 paused = mIsScriptPaused ? 1 : 0;
    const Status status =
        mActive.Table().ProcessScriptDebug(mInstanceOrNull,
                                           {reinterpret_cast<const uint8*>(payload.data()), payload.size()},
                                           {output.GetData(), output.GetSize()},
                                           &written,
                                           &paused);
    if (status != Status::Ok || written > output.GetSize() || paused > 1 ||
        protocol::ValidUtf8({reinterpret_cast<const char*>(output.GetData()), written}) == false)
    {
        EmitCommandResult(requestId, CommandStatus::InvalidRequest, "script-debug request rejected");
        return;
    }
    mIsScriptPaused = paused != 0;
    EmitCommandResult(requestId, CommandStatus::Ok, {reinterpret_cast<const char*>(output.GetData()), written});
    if (mState == PlayState::Paused && mIsScriptPaused == false && mIsStepRequested == true)
    {
        // The interrupted Step still owes its advancing Update. Account for the tick here, as Step does, so a
        // Step or Reload already queued behind this command starts from a completed tick.
        stepFrame();
    }
}

void HostSession::handleReloadAsset(const Message& command, uint64 requestId) noexcept
{
    uint64 assetId = 0;
    uint64 digest = 0;
    std::string_view encoded;
    if (mPresenterOrNull == nullptr || command.GetHexId("asset_id", assetId) == false ||
        assetId != game_api::kFrameClearAssetId || command.GetHexId("digest", digest) == false ||
        command.GetStringView("artifact", encoded) == false || encoded.size() != game_api::kFrameClearArtifactBytes * 2)
    {
        EmitCommandResult(requestId,
                          CommandStatus::InvalidRequest,
                          "only the host frame-clear configuration is supported");
        return;
    }
    StaticArray<uint8, game_api::kFrameClearArtifactBytes> bytes{};
    for (usize i = 0; i < encoded.size(); ++i)
    {
        const char digit = encoded[i];
        if ((digit < '0' || digit > '9') && (digit < 'a' || digit > 'f'))
        {
            EmitCommandResult(requestId, CommandStatus::InvalidRequest, "invalid cooked artifact encoding");
            return;
        }
        const uint8 nibble = static_cast<uint8>(digit <= '9' ? digit - '0' : digit - 'a' + HEXADECIMAL_LETTER_OFFSET);
        bytes[i / 2] = static_cast<uint8>((bytes[i / 2] * HEXADECIMAL_BASE) | nibble);
    }
    if (mServices.PrepareResource(assetId) == false ||
        mPresenterOrNull->ReplaceClearConfiguration({bytes.GetData(), bytes.GetSize()}, digest) == false)
    {
        EmitCommandResult(requestId,
                          CommandStatus::ReloadRejected,
                          "configuration validation failed; previous asset retained");
        return;
    }
    // PrepareResource completed all fallible storage work before commit.
    const bool isResourceSet = mServices.SetResource(assetId, digest);
    LUDUS_REQUIRE(isResourceSet);
    EmitCommandResult(requestId, CommandStatus::Ok, "frame-clear configuration replaced");
}

void HostSession::handleSetFastForward(const Message& command, uint64 requestId) noexcept
{
    bool shouldFastForward = false;
    if ((mState != PlayState::Running && mState != PlayState::Paused) ||
        command.GetBool("fast_forward", shouldFastForward) == false)
    {
        EmitCommandResult(requestId,
                          CommandStatus::InvalidRequest,
                          "fast-forward needs a running or paused game and a boolean value");
        return;
    }
    mIsFastForwarding = shouldFastForward;
    EmitCommandResult(requestId,
                      CommandStatus::Ok,
                      shouldFastForward == true ? "fast-forward enabled" : "normal speed");
}

void HostSession::handlePause(uint64 requestId) noexcept
{
    if (mState == PlayState::Running)
    {
        // A tick finished by the debugger in this control pump still needs its advancing Update. Run it before
        // the work gate and Quiesce, so it completes under the same conditions as the rest of the tick.
        if (settleInterruptedTick() == false)
        {
            EmitCommandResult(requestId,
                              mIsScriptPaused == true ? CommandStatus::Busy : CommandStatus::InvalidRequest,
                              mIsScriptPaused == true
                                  ? "tick stopped at another script breakpoint; use script-debug resume or Stop"
                                  : "update failed before pause");
            return;
        }
        mServices.GateWork();
        // Quiesce is a reload-capability callback; a mandatory-only module
        // may lack it. Host-level pause still stops simulation advance via
        // the Paused state even when the module has no Quiesce hook.
        if (ModuleHasReload() == true && mActive.Table().Quiesce != nullptr)
        {
            if (mActive.Table().Quiesce(mInstanceOrNull) != game_api::Status::Ok)
            {
                mServices.Activate();
                EmitCommandResult(requestId, CommandStatus::InvalidRequest, "quiesce failed");
                return;
            }
        }
        if (mServices.OutstandingWork() != 0)
        {
            mServices.Activate();
            if (ModuleHasReload() == true && mActive.Table().Resume != nullptr &&
                mActive.Table().Resume(mInstanceOrNull) != Status::Ok)
            {
                mServices.GateWork();
                mState = PlayState::CleanupUnknown;
                EmitCommandResult(requestId, CommandStatus::RestartRequired, "resume after busy pause failed");
                return;
            }
            EmitCommandResult(requestId, CommandStatus::Busy, "work leases have not drained");
            return;
        }
        mIsQuiesced = true;
        mState = PlayState::Paused;
        if (mPresenterOrNull != nullptr)
        {
            mPresenterOrNull->ResetInput();
        }
    }
    EmitCommandResult(requestId, CommandStatus::Ok, PlayStateName(mState));
}

void HostSession::handleResume(uint64 requestId) noexcept
{
    if (mState == PlayState::Paused)
    {
        mServices.Activate();
        if (ModuleHasReload() == true && mActive.Table().Resume != nullptr)
        {
            if (mActive.Table().Resume(mInstanceOrNull) != game_api::Status::Ok)
            {
                mServices.GateWork();
                mIsQuiesced = false;
                mState = PlayState::CleanupUnknown;
                EmitCommandResult(requestId, CommandStatus::RestartRequired, "resume failed");
                return;
            }
        }
        mIsQuiesced = false;
        mState = PlayState::Running;
        if (mPresenterOrNull != nullptr)
        {
            mPresenterOrNull->ResetInput();
        }
    }
    EmitCommandResult(requestId, CommandStatus::Ok, PlayStateName(mState));
}

void HostSession::handleStep(uint64 requestId) noexcept
{
    if (mState == PlayState::Paused)
    {
        mIsStepRequested = true;
        stepFrame();
        if (mIsScriptPaused == true)
        {
            EmitCommandResult(requestId,
                              CommandStatus::Busy,
                              "step stopped at a script breakpoint; script-debug resume finishes its tick, or Stop");
            return;
        }
        EmitCommandResult(requestId,
                          mState == PlayState::Failed ? CommandStatus::InvalidRequest : CommandStatus::Ok,
                          mState == PlayState::Failed ? "step failed" : "stepped");
    }
    else
    {
        EmitCommandResult(requestId, CommandStatus::InvalidRequest, "step only while paused");
    }
}

void HostSession::handleReload(const Message& command, uint64 requestId) noexcept
{
    std::string_view path;
    uint64 generation = 0;
    if (command.GetStringView("module_path", path) == false || command.GetHexId("generation", generation) == false)
    {
        EmitCommandResult(requestId, CommandStatus::InvalidRequest, "reload needs module_path+generation");
        return;
    }
    const CommandStatus status = ReloadTo(path, generation);
    EmitCommandResult(requestId, status, protocol::CommandStatusName(status));
}

void HostSession::handleReadProperties(uint64 requestId) noexcept
{
    const CommandStatus status = PublishProperties(requestId);
    EmitCommandResult(requestId, status, protocol::CommandStatusName(status));
}

void HostSession::handleApplyEdits(const Message& command, uint64 requestId) noexcept
{
    const CommandStatus status = ApplyPropertyEdits(command);
    EmitCommandResult(requestId, status, protocol::CommandStatusName(status));
    if (status == CommandStatus::Ok || status == CommandStatus::StaleRevision)
    {
        // The retained result proves the mutation outcome. A bounded value
        // transfer can be retried independently if a slow reader fills it.
        (void)PublishProperties(requestId);
    }
}
} // namespace ludus::runtime::game_host
