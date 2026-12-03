#include "internal/reload_transaction.h"

#include "internal/identity.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/runtime/game_api/api.h>
#include <ludus/runtime/game_host/protocol.h>

namespace ludus::runtime::game_host
{
namespace
{
using game_api::ByteSpan;
using game_api::ByteView;
using game_api::CheckpointHeader;
using game_api::CreateInfo;
using game_api::GameCandidate;
using game_api::GameInstance;
using game_api::Status;
using ludus::foundation::Array;
using ludus::foundation::Move;
using ludus::foundation::uint8;
using protocol::CommandStatus;
using protocol::ReloadPhase;

// Checkpoint body cap (design 8): 16 MiB.
constexpr usize MAX_CHECKPOINT_BODY_BYTES = 16'777'216;

// Thanks to Glenn Fowler, Landon Curt Noll and Phong Vo, "FNV Hash",
// "FNV-1a alternate algorithm" and "Parameters of the FNV-1/FNV-1a hash":
// https://www.isthe.com/chongo/tech/comp/fnv/ . Adopt the XOR/multiply sequence
// and published constants for a non-cryptographic hash; collisions remain possible.
// FNV-1a over the body for host-side envelope digest validation.
constexpr uint64 FNV_OFFSET_BASIS = 0xCBF29CE484222325ULL;
constexpr uint64 FNV_PRIME = 0x100000001B3ULL;
[[nodiscard]] uint64 ComputeCheckpointDigest(const uint8* data, usize size) noexcept
{
    uint64 hash = FNV_OFFSET_BASIS;
    for (usize i = 0; i < size; ++i)
    {
        hash ^= data[i];
        hash *= FNV_PRIME;
    }
    return hash;
}

// Validate the checkpoint envelope the module produced BEFORE trusting the body
// (design 8; review finding 6): bounded format version, non-zero schema, body
// length agreeing with what was written, and a matching digest. The host does
// not interpret the body (that is the module's schema) but it refuses to carry
// a self-inconsistent envelope across the boundary.
[[nodiscard]] bool ValidateCheckpointEnvelope(const CheckpointHeader& header, const uint8* body, usize written) noexcept
{
    if (header.FormatVersion != 1 || header.SchemaVersion == 0)
    {
        return false;
    }
    if (header.BodyLength != written || written == 0 || written > MAX_CHECKPOINT_BODY_BYTES)
    {
        return false;
    }
    return ComputeCheckpointDigest(body, written) == header.BodyDigest;
}
} // namespace

ReloadOutcome ReloadTransaction::Execute(const ReloadRequest& request,
                                         ReloadActiveGeneration inoutActive,
                                         const ReloadObserver& observer) noexcept
{
    LUDUS_ASSERT(inoutActive.InstanceOrNull != nullptr);
    LUDUS_ASSERT(observer.Context != nullptr);
    LUDUS_ASSERT(observer.ReportPhase != nullptr);
    LUDUS_ASSERT(observer.PublishGeneration != nullptr);
    // Phase 1 Validate: load B from a distinct immutable path and copy its
    // Query table. A keeps running on load/query failure (design 7).
    observer.ReportPhase(observer.Context, ReloadPhase::Validate);
    LoadedModule candidateModule;
    const LoadStatus loadStatus = LoadModule(request.ModulePath,
                                             request.NewGeneration,
                                             CurrentHostIdentity(),
                                             CurrentAbiMajor(),
                                             CurrentAbiMinor(),
                                             candidateModule);
    if (loadStatus != LoadStatus::Ok)
    {
        observer.ReportPhase(observer.Context, ReloadPhase::Rejected);
        return
        {
            .Status = loadStatus == LoadStatus::IdentityRejected ? CommandStatus::IncompatibleModule
                                                                 : CommandStatus::ReloadRejected,
        };
    }
    if (game_api::HasCapability(candidateModule.Metadata().Capabilities, game_api::Capability::Reload) == false)
    {
        observer.ReportPhase(observer.Context, ReloadPhase::Rejected);
        return { .Status = CommandStatus::RestartRequired };
    }

    // Recoverable rejection: discard the candidate module, restore A to its
    // EXACT prior pause state (do NOT resume a previously-paused A), re-emit the
    // phase and return the status. A keeps its instance/state/resources.
    const auto reject = [&](CommandStatus status) noexcept -> ReloadOutcome {
        if (request.IsPaused == false)
        {
            inoutActive.Services.Activate();
            // A was running: it was quiesced for the attempt, so resume it. A
            // Resume failure means A's liveness is uncertain -> restart.
            if (inoutActive.Module.Table().Resume != nullptr &&
                inoutActive.Module.Table().Resume(inoutActive.InstanceOrNull) != Status::Ok)
            {
                inoutActive.Services.GateWork();
                inoutActive.IsQuiesced = false;
                observer.ReportPhase(observer.Context, ReloadPhase::Rejected);
                return { .Status = CommandStatus::RestartRequired, .IsCleanupUnknown = true };
            }
            inoutActive.IsQuiesced = false;
        }
        observer.ReportPhase(observer.Context, ReloadPhase::Rejected);
        return { .Status = status };
    };

    // Phase 2 Quiesce: gate dispatch and pause A if it was running. A paused A
    // is already quiesced; do not double-quiesce.
    observer.ReportPhase(observer.Context, ReloadPhase::Quiesce);
    inoutActive.Services.GateWork();
    if (request.IsPaused == false)
    {
        if (inoutActive.Module.Table().Quiesce(inoutActive.InstanceOrNull) != Status::Ok)
        {
            // Quiesce failed without mutating A: restore running state directly.
            inoutActive.Services.Activate();
            observer.ReportPhase(observer.Context, ReloadPhase::Rejected);
            return { .Status = CommandStatus::ReloadRejected };
        }
    }
    if (inoutActive.Services.OutstandingWork() != 0)
    {
        return reject(CommandStatus::Busy);
    }
    inoutActive.IsQuiesced = true;

    // Phase 3 Snapshot: write A's read-only checkpoint into bounded host storage,
    // then validate the host envelope (format/schema/length/digest) before it is
    // trusted (design 8; review finding 6).
    observer.ReportPhase(observer.Context, ReloadPhase::Snapshot);
    usize bodySize = 0;
    if (inoutActive.Module.Table().CheckpointSize == nullptr ||
        inoutActive.Module.Table().CheckpointSize(inoutActive.InstanceOrNull, &bodySize) != Status::Ok ||
        bodySize == 0 || bodySize > MAX_CHECKPOINT_BODY_BYTES)
    {
        return reject(CommandStatus::ReloadRejected);
    }
    Array<uint8> body;
    if (body.TryResize(bodySize) == false)
    {
        return reject(CommandStatus::ReloadRejected); // A keeps running unchanged.
    }
    CheckpointHeader header = {};
    ByteSpan span = {body.GetData(), body.GetSize()};
    usize written = 0;
    if (inoutActive.Module.Table().WriteCheckpoint(inoutActive.InstanceOrNull, &header, span, &written) != Status::Ok ||
        written != bodySize)
    {
        return reject(CommandStatus::ReloadRejected);
    }
    if (ValidateCheckpointEnvelope(header, body.GetData(), written) == false || header.ProjectId != request.ProjectId ||
        header.GameId != request.GameId || header.ModuleBuildId != request.ActiveGeneration ||
        header.SchemaVersion != inoutActive.Module.Metadata().CheckpointSchemaVersion)
    {
        return reject(CommandStatus::ReloadRejected);
    }

    // Phase 4 Stage: create and validate B from the checkpoint in a staging
    // context. Candidate B gets a staging-scoped service provider (its own
    // allocation ledger and resource generation), so staging cannot mutate A's
    // active resources (design 7; review finding 6). All fallible work happens
    // here, BEFORE commit. B is created paused.
    observer.ReportPhase(observer.Context, ReloadPhase::Stage);
    HostServiceProvider stagingServices;
    if (stagingServices.IsValid() == false)
    {
        return reject(CommandStatus::ReloadRejected);
    }
    if (stagingServices.CopyResourcesFrom(inoutActive.Services) == false)
    {
        return reject(CommandStatus::ReloadRejected);
    }
    CreateInfo createInfo{};
    createInfo.StructSize = static_cast<uint32>(sizeof(CreateInfo));
    createInfo.Services = &stagingServices.Services();
    createInfo.ProjectId = request.ProjectId;
    createInfo.GameId = request.GameId;
    createInfo.ModuleGeneration = request.NewGeneration;
    GameCandidate* candidateOrNull = nullptr;
    const auto discard = [&](CommandStatus status) noexcept -> ReloadOutcome {
        if (candidateOrNull != nullptr)
        {
            stagingServices.Retire();
            candidateModule.Table().DiscardCandidate(candidateOrNull);
            candidateOrNull = nullptr;
        }
        const ReloadOutcome outcome = reject(status);
        if (stagingServices.OutstandingAllocations() != 0 || stagingServices.OutstandingWork() != 0)
        {
            mRetiredModule = Move(candidateModule);
            mRetiredServices = Move(stagingServices);
            mRetiredModule.PinUntilProcessExit();
            mRetiredServices.PinUntilProcessExit();
            return { .Status = CommandStatus::RestartRequired, .IsCleanupUnknown = true };
        }
        return outcome;
    };
    const ByteView bodyView{body.GetData(), body.GetSize()};
    const Status createStatus =
        candidateModule.Table().CreateCandidate(&createInfo, &header, bodyView, &candidateOrNull);
    if (createStatus != Status::Ok || candidateOrNull == nullptr)
    {
        return discard(createStatus == Status::MigrationUnsupported ? CommandStatus::RestartRequired
                                                                    : CommandStatus::ReloadRejected);
    }
    if (candidateModule.Table().ValidateCandidate(candidateOrNull) != Status::Ok)
    {
        return discard(CommandStatus::ReloadRejected);
    }

    // Promote the candidate to B's live instance (still pre-commit from the
    // host's perspective: all fallible work is done, the host swap below is
    // allocation-free and non-failing). A CommitCandidate failure here is still
    // a recoverable rejection because nothing in the host has changed yet.
    GameInstance* newInstanceOrNull = nullptr;
    if (candidateModule.Table().CommitCandidate(candidateOrNull, &newInstanceOrNull) != Status::Ok ||
        newInstanceOrNull == nullptr)
    {
        return discard(CommandStatus::ReloadRejected);
    }

    // Phase 5 Commit: the allocation-free, non-failing host swap. From here on
    // there is no rollback; B is live. No user callback or allocation runs
    // inside the swap itself.
    observer.ReportPhase(observer.Context, ReloadPhase::Commit);
    GameInstance* oldInstance = inoutActive.InstanceOrNull;
    LUDUS_ASSERT(oldInstance != nullptr);
    mRetiredModule = Move(inoutActive.Module);
    mRetiredServices = Move(inoutActive.Services);
    inoutActive.InstanceOrNull = newInstanceOrNull;
    inoutActive.Module = Move(candidateModule);
    inoutActive.Services = Move(stagingServices);
    inoutActive.IsQuiesced = true;
    observer.PublishGeneration(observer.Context, request.NewGeneration);

    // Phase 6 Retire: destroy A with its own code in a retired context, then
    // release A's loader reference (only after its instance is destroyed and its
    // services drained). Uncertain retirement disables further reload.
    observer.ReportPhase(observer.Context, ReloadPhase::Retire);
    mRetiredServices.Retire();
    mRetiredModule.Table().Destroy(oldInstance);
    if (mRetiredServices.OutstandingAllocations() != 0 || mRetiredServices.OutstandingWork() != 0)
    {
        // A left host allocations outstanding: residency is uncertain. Keep B
        // active but require restart rather than release code with live refs.
        mRetiredModule.PinUntilProcessExit();
        mRetiredServices.PinUntilProcessExit();
        observer.ReportPhase(observer.Context, ReloadPhase::Rejected);
        return { .Status = CommandStatus::RestartRequired, .IsCleanupUnknown = true };
    }
    if (mRetiredModule.Close() == false)
    {
        mRetiredServices.PinUntilProcessExit();
        // dlclose failed: the old image's residency is uncertain (design 8).
        observer.ReportPhase(observer.Context, ReloadPhase::Rejected);
        return { .Status = CommandStatus::RestartRequired, .IsCleanupUnknown = true };
    }

    // Resume B only if A was running before the reload (preserve prior pause).
    if (request.IsPaused == false)
    {
        inoutActive.Services.Activate();
        if (inoutActive.Module.Table().Resume != nullptr &&
            inoutActive.Module.Table().Resume(inoutActive.InstanceOrNull) != Status::Ok)
        {
            inoutActive.Services.GateWork();
            inoutActive.IsQuiesced = false;
            return { .Status = CommandStatus::RestartRequired, .IsCleanupUnknown = true };
        }
        inoutActive.IsQuiesced = false;
    }

    observer.ReportPhase(observer.Context, ReloadPhase::Done);
    return {};
}

} // namespace ludus::runtime::game_host
