#include <ludus/runtime/world_data_publication/publisher.hpp>

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/lifetime.h>

#include "internal/stream.hpp"

#include <new>

namespace ludus::runtime::world_data
{
/// @cond INTERNAL
struct internal::SnapshotAccess final
{
    static void SetIdentity(WorldDataSnapshot& outSnapshot, graphics::rhi::DeviceHandle device, uint64 id) noexcept
    {
        outSnapshot.mDevice = device;
        outSnapshot.mId = id;
    }
    static void SetRevision(WorldDataSnapshot& outSnapshot, uint64 revision) noexcept
    {
        outSnapshot.mRevision = revision;
    }
    static void SetStreamCount(WorldDataSnapshot& outSnapshot, usize streamCount) noexcept
    {
        outSnapshot.mStreamCount = streamCount;
    }
    static void SetStream(WorldDataSnapshot& outSnapshot, usize stream, const LeaseOwner& lease) noexcept
    {
        outSnapshot.mStreams[stream] = lease;
    }
    static void
    SetSceneInput(WorldDataSnapshot& outSnapshot, usize input, const WorldSceneInputVersion& version) noexcept
    {
        outSnapshot.mSceneInputs[input] = version;
    }
    [[nodiscard]] static const LeaseOwner& GetStream(const WorldDataSnapshot& snapshot, usize stream) noexcept
    {
        return snapshot.mStreams[stream];
    }
};
/// @endcond

namespace
{
using graphics::rhi::RasterStatus;
using internal::PublicationStream;
using internal::SnapshotAccess;
using internal::StreamOutcome;
using variables::Progress;

using SceneInputs = foundation::StaticArray<WorldSceneInputVersion, WORLD_SCENE_INPUT_COUNT>;

/// One World revision on its way to a snapshot.
struct Candidate final
{
    /// Zero when the slot is free.
    uint64 Id = 0;
    uint64 Revision = 0;
    /// Newest later revision with the same records and scene inputs.
    uint64 LastRevision = 0;
    SceneInputs Scene{};
    /// Streams whose copy holds the revision.
    foundation::StaticArray<bool, MAX_DECLARATIONS> IsCaptured{};
    usize CapturedCount = 0;
    foundation::time::Timestamp Submitted{};
    uint64 Polls = 0;
    /// Blocked with the cause and repair once the preparation failed.
    WorldDataPublicationStatus Failure;

    [[nodiscard]] bool HasFailed() const noexcept
    {
        return Failure.State == Progress::Blocked;
    }
};

[[nodiscard]] bool Represents(uint64 first, uint64 last, uint64 revision) noexcept
{
    return first <= revision && revision <= last;
}

[[nodiscard]] bool Represents(const WorldDataRecords& records, uint64 revision) noexcept
{
    return records.Version != 0 && Represents(records.FirstRevision, records.LastRevision, revision);
}

[[nodiscard]] bool AreWellFormed(const WorldDataRecords& records) noexcept
{
    constexpr uint64 MAX_ROWS = ~uint32{0};
    const usize count = records.GetActiveCount();
    return records.Version == 0 ||
           (records.Bytes.IsValid() == true && records.Members.IsValid() == true &&
            records.Elements.IsValid() == true && records.ChangedRows.IsValid() == true && records.Stride != 0 &&
            records.Stride % sizeof(uint32) == 0 && count <= records.Capacity && records.Capacity <= MAX_ROWS &&
            records.Bytes.GetSize() / records.Stride == count && records.Bytes.GetSize() % records.Stride == 0);
}

[[nodiscard]] std::string_view GetMessage(WorldDataPublicationCause cause) noexcept
{
    switch (cause)
    {
        case WorldDataPublicationCause::None:
            return "";
        case WorldDataPublicationCause::InvalidRecords:
            return "Submit the records of WorldDataSession::GetRecords unmodified";
        case WorldDataPublicationCause::Limit:
            return "Narrow the World query. The records exceed the device's storage buffer range";
        case WorldDataPublicationCause::Budget:
            return "Raise MaxBufferBytes to at least RequiredBytes, or narrow the World query";
        case WorldDataPublicationCause::DeviceMemory:
            return "Free device memory, then Retry";
        case WorldDataPublicationCause::HostMemory:
            return "Free host memory, then submit the World again";
        case WorldDataPublicationCause::Transfer:
            return "Retry the upload. If it fails again, check the device's validation output";
        case WorldDataPublicationCause::SceneInput:
            return "Repair the failed scene input, then submit the World again";
        case WorldDataPublicationCause::DeviceLost:
            return "Call Restore with a new device, then submit the World again";
    }
    return "";
}
} // namespace

struct WorldDataPublisher::State final
{
    internal::UploadContext Context;
    foundation::StaticArray<PublicationStream, MAX_DECLARATIONS> Streams{};
    /// Replaced by later submissions.
    Candidate Waiting;
    /// Frozen until it is published, fails or is cancelled.
    Candidate Preparing;
    foundation::SharedPtr<const WorldDataSnapshot> Drawable;
    uint64 RepresentedRevision = 0;
    /// Activation and revision of the newest submission.
    uint64 Activation = 0;
    uint64 Revision = 0;
    uint64 LastId = 0;
    WorldDataPublicationStatus Status;
    bool IsLost = false;
    /// Set while the newest submission was rejected and nothing holds it.
    WorldDataPublicationStatus Rejection;

    [[nodiscard]] usize GetStreamCount() const noexcept
    {
        return Context.Description.StreamCount;
    }

    [[nodiscard]] Progress Block(WorldDataPublicationCause cause, usize stream, const StreamOutcome& outcome) noexcept
    {
        Status =
        {
            .State = Progress::Blocked,
            .Cause = cause,
            .Stream = stream,
            .RequiredBytes = outcome.RequiredBytes,
            .AllowedBytes = outcome.AllowedBytes,
            .Message = GetMessage(cause),
        };
        return Progress::Blocked;
    }

    [[nodiscard]] Progress
    Reject(WorldDataPublicationCause cause, usize stream, const StreamOutcome& outcome = {}) noexcept
    {
        ++Context.Counters.Failures;
        const Progress progress = Block(cause, stream, outcome);
        Rejection = Status;
        return progress;
    }

    /// Keep the failed preparation and its diagnostic until Retry or a newer submission replaces it.
    [[nodiscard]] Progress
    Fail(WorldDataPublicationCause cause, usize stream, const StreamOutcome& outcome = {}) noexcept
    {
        ++Context.Counters.Failures;
        const Progress progress = Block(cause, stream, outcome);
        Preparing.Failure = Status;
        return progress;
    }

    /// Report the newest work after a failed preparation: a rejected submission, a replacement that still waits
    /// for records, or the failure itself.
    [[nodiscard]] Progress ReportFailure() noexcept
    {
        if (IsRejected() == false && Waiting.Id != 0)
        {
            return Wait(WorldDataPublicationWait::Records, FindMissingStream());
        }
        Status = IsRejected() == true ? Rejection : Preparing.Failure;
        return Progress::Blocked;
    }

    [[nodiscard]] Progress Wait(WorldDataPublicationWait wait, usize stream = MAX_DECLARATIONS) noexcept
    {
        Status = { .State = Progress::Pending, .Wait = wait, .Stream = stream };
        return Progress::Pending;
    }

    [[nodiscard]] bool IsRejected() const noexcept
    {
        return Rejection.State == Progress::Blocked;
    }

    [[nodiscard]] bool IsRequired(usize input) const noexcept
    {
        return Context.Description.IsSceneInputRequired[input];
    }

    [[nodiscard]] bool IsSceneReady(const Candidate& candidate) const noexcept
    {
        for (usize i = 0; i < WORLD_SCENE_INPUT_COUNT; ++i)
        {
            if (IsRequired(i) == true && candidate.Scene[i].Version == 0)
            {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool HasSameScene(const SceneInputs& left, const SceneInputs& right) const noexcept
    {
        for (usize i = 0; i < WORLD_SCENE_INPUT_COUNT; ++i)
        {
            if (left[i].Version != right[i].Version)
            {
                return false;
            }
        }
        return true;
    }

    /// Whether the drawable snapshot has the submitted records and scene inputs.
    [[nodiscard]] bool IsDrawable(const WorldDataSubmission& submission, const SceneInputs& scene) const noexcept
    {
        if (Drawable.Get() == nullptr)
        {
            return false;
        }
        for (usize i = 0; i < GetStreamCount(); ++i)
        {
            if (SnapshotAccess::GetStream(*Drawable, i)->Identity != internal::GetIdentity(submission.Records[i]))
            {
                return false;
            }
        }
        for (usize i = 0; i < WORLD_SCENE_INPUT_COUNT; ++i)
        {
            if (scene[i].Version != Drawable->GetSceneInput(static_cast<WorldSceneInput>(i)).Version)
            {
                return false;
            }
        }
        return true;
    }

    /// Whether the preparing snapshot, failed or not, has the submitted records and scene inputs. A scene input that
    /// is not known yet matches only at the same revision.
    [[nodiscard]] bool IsPreparing(const WorldDataSubmission& submission, const SceneInputs& scene) const noexcept
    {
        if (Preparing.Id == 0 || HasSameScene(Preparing.Scene, scene) == false ||
            (IsSceneReady(Preparing) == false && submission.Revision != Preparing.Revision))
        {
            return false;
        }
        for (usize i = 0; i < GetStreamCount(); ++i)
        {
            if (Streams[i].GetFrozen() != internal::GetIdentity(submission.Records[i]))
            {
                return false;
            }
        }
        return true;
    }

    void DropPreparing() noexcept
    {
        for (usize i = 0; i < GetStreamCount(); ++i)
        {
            Streams[i].Cancel(Context);
        }
        Preparing = {};
    }

    /// Copy every record array that represents the waiting revision. False when memory is exhausted.
    [[nodiscard]] bool TryGather(BorrowedView<const WorldDataRecords> records, usize& outStream) noexcept
    {
        for (usize i = 0; i < GetStreamCount(); ++i)
        {
            if (Waiting.IsCaptured[i] == true || Represents(records[i], Waiting.Revision) == false)
            {
                continue;
            }
            if (Streams[i].TryCapture(records[i]) == false)
            {
                outStream = i;
                return false;
            }
            Waiting.IsCaptured[i] = true;
            ++Waiting.CapturedCount;
        }
        return true;
    }

    /// Whether a stream has already moved past the waiting revision without publishing it.
    [[nodiscard]] bool IsUnreachable(BorrowedView<const WorldDataRecords> records) const noexcept
    {
        for (usize i = 0; i < GetStreamCount(); ++i)
        {
            if (Waiting.IsCaptured[i] == false && records[i].Version != 0 &&
                records[i].FirstRevision > Waiting.Revision)
            {
                return true;
            }
        }
        return false;
    }

    void StartWaiting(uint64 revision, const SceneInputs& scene) noexcept
    {
        Context.Counters.Coalesced += Waiting.Id != 0 ? 1 : 0;
        Waiting =
        {
            .Id = ++LastId,
            .Revision = revision,
            .LastRevision = revision,
            .Scene = scene,
            .Submitted = foundation::time::Now(),
            .Failure = {},
        };
    }

    [[nodiscard]] bool TryFreeze() noexcept
    {
        if (Waiting.Id == 0 || Waiting.CapturedCount != GetStreamCount() ||
            (Preparing.Id != 0 && Preparing.HasFailed() == false))
        {
            return false;
        }
        DropPreparing();
        for (usize i = 0; i < GetStreamCount(); ++i)
        {
            Streams[i].Freeze();
        }
        Preparing = Waiting;
        Waiting = {};
        return true;
    }

    /// Continue every upload. Returns Ready when all inputs of the snapshot are complete.
    [[nodiscard]] Progress Prepare() noexcept
    {
        Progress progress = Progress::Ready;
        for (usize i = 0; i < GetStreamCount(); ++i)
        {
            const internal::LeaseOwner drawable =
                Drawable.Get() == nullptr ? internal::LeaseOwner{} : SnapshotAccess::GetStream(*Drawable, i);
            const StreamOutcome outcome = Streams[i].Advance(Context, drawable);
            if (outcome.Cause == WorldDataPublicationCause::DeviceLost)
            {
                return Lose();
            }
            if (outcome.Cause != WorldDataPublicationCause::None)
            {
                return Fail(outcome.Cause, i, outcome);
            }
            if (outcome.IsReady() == false && progress == Progress::Ready)
            {
                progress = Wait(outcome.Wait, i);
            }
        }
        if (progress == Progress::Ready && IsSceneReady(Preparing) == false)
        {
            return Wait(WorldDataPublicationWait::SceneInputs);
        }
        return progress;
    }

    [[nodiscard]] Progress Publish() noexcept
    {
        foundation::SharedPtr<WorldDataSnapshot> snapshot;
        if (foundation::TryMakeShared(foundation::GetSystemAllocationDomain(), snapshot) !=
            foundation::OwnershipStatus::Ok)
        {
            return Fail(WorldDataPublicationCause::HostMemory, MAX_DECLARATIONS);
        }
        SnapshotAccess::SetIdentity(*snapshot, Context.Device, Preparing.Id);
        SnapshotAccess::SetRevision(*snapshot, Preparing.Revision);
        SnapshotAccess::SetStreamCount(*snapshot, GetStreamCount());
        for (usize i = 0; i < GetStreamCount(); ++i)
        {
            SnapshotAccess::SetStream(*snapshot, i, Streams[i].GetLease());
        }
        for (usize i = 0; i < WORLD_SCENE_INPUT_COUNT; ++i)
        {
            SnapshotAccess::SetSceneInput(*snapshot, i, Preparing.Scene[i]);
        }
        Drawable = snapshot;
        RepresentedRevision = Preparing.LastRevision;
        WorldDataPublicationCounters& counters = Context.Counters;
        foundation::time::Duration elapsed;
        (void)foundation::time::TryElapsed(Preparing.Submitted, foundation::time::Now(), elapsed);
        ++counters.Publications;
        counters.LastLatencyPolls = Preparing.Polls;
        counters.LastLatencyNanoseconds = elapsed.Nanoseconds;
        counters.MaxLatencyPolls =
            counters.MaxLatencyPolls < Preparing.Polls ? Preparing.Polls : counters.MaxLatencyPolls;
        counters.MaxLatencyNanoseconds =
            counters.MaxLatencyNanoseconds < elapsed.Nanoseconds ? elapsed.Nanoseconds : counters.MaxLatencyNanoseconds;
        // The snapshot holds the leases now.
        DropPreparing();
        return Progress::Ready;
    }

    [[nodiscard]] Progress Lose() noexcept
    {
        IsLost = true;
        ++Context.Counters.Failures;
        for (PublicationStream& stream : Streams)
        {
            stream.Abandon();
        }
        Context.TransfersInFlight = 0;
        Context.Pool->Abandon();
        Drawable.Reset();
        RepresentedRevision = 0;
        Waiting = {};
        Preparing = {};
        return Block(WorldDataPublicationCause::DeviceLost, MAX_DECLARATIONS, {});
    }

    [[nodiscard]] Progress Settle() noexcept
    {
        if (IsRejected() == true)
        {
            Status = Rejection;
            return Progress::Blocked;
        }
        if (Waiting.Id != 0)
        {
            return Wait(WorldDataPublicationWait::Records, FindMissingStream());
        }
        Status = { .State = Drawable.Get() == nullptr ? Progress::Pending : Progress::Ready };
        if (Drawable.Get() == nullptr)
        {
            Status.Wait = WorldDataPublicationWait::Records;
        }
        return Status.State;
    }

    [[nodiscard]] usize FindMissingStream() const noexcept
    {
        for (usize i = 0; i < GetStreamCount(); ++i)
        {
            if (Waiting.IsCaptured[i] == false)
            {
                return i;
            }
        }
        return MAX_DECLARATIONS;
    }

    [[nodiscard]] Progress Submit(const WorldDataSubmission& submission) noexcept;
    [[nodiscard]] Progress Advance() noexcept;
};

Progress WorldDataPublisher::State::Submit(const WorldDataSubmission& submission) noexcept
{
    const usize sceneCount = submission.SceneInputs.GetSize();
    if (submission.Revision == 0 || submission.Records.IsValid() == false ||
        submission.Records.GetSize() != GetStreamCount() || submission.SceneInputs.IsValid() == false ||
        (sceneCount != 0 && sceneCount != WORLD_SCENE_INPUT_COUNT))
    {
        return Progress::Denied;
    }
    SceneInputs scene{};
    for (usize i = 0; i < sceneCount; ++i)
    {
        scene[i] = submission.SceneInputs[i];
        if (scene[i].Version != 0 &&
            Represents(scene[i].FirstRevision, scene[i].LastRevision, submission.Revision) == false)
        {
            return Progress::Denied;
        }
    }
    uint64 activation = 0;
    for (const WorldDataRecords& records : submission.Records)
    {
        activation = records.Activation > activation ? records.Activation : activation;
    }
    if (activation < Activation || (activation == Activation && submission.Revision < Revision))
    {
        return Progress::Denied;
    }
    if (activation != Activation)
    {
        // Work for the previous World must not reach the screen after this one.
        Context.Counters.Cancellations += Preparing.Id != 0 ? 1 : 0;
        DropPreparing();
        Waiting = {};
        Activation = activation;
    }
    Revision = submission.Revision;
    Rejection = {};
    for (usize i = 0; i < GetStreamCount(); ++i)
    {
        const WorldDataRecords& records = submission.Records[i];
        if (AreWellFormed(records) == false)
        {
            return Reject(WorldDataPublicationCause::InvalidRecords, i);
        }
        if (records.Version == 0)
        {
            continue;
        }
        if (Streams[i].Observe(records) == false)
        {
            return Reject(WorldDataPublicationCause::HostMemory, i);
        }
        const uint64 requiredBytes = internal::GetActiveBytes(internal::GetIdentity(records));
        if (requiredBytes > Context.MaxStorageBytes)
        {
            return Reject(WorldDataPublicationCause::Limit,
                          i,
                          { .RequiredBytes = requiredBytes, .AllowedBytes = Context.MaxStorageBytes });
        }
    }
    ++Context.Counters.Submissions;
    bool isComplete = true;
    for (const WorldDataRecords& records : submission.Records)
    {
        isComplete = isComplete == true && Represents(records, submission.Revision) == true;
    }
    const bool isIdle = Preparing.Id == 0 || Preparing.HasFailed() == true;
    if (isComplete == true && isIdle == true && IsDrawable(submission, scene) == true)
    {
        DropPreparing();
        Waiting = {};
        ++Context.Counters.Reused;
        RepresentedRevision = submission.Revision;
        return Settle();
    }
    if (isComplete == true && IsPreparing(submission, scene) == true)
    {
        // Anything that waits is older than the state being prepared.
        Context.Counters.Coalesced += Waiting.Id != 0 ? 1 : 0;
        Waiting = {};
        if (Preparing.HasFailed() == true)
        {
            // Unchanged inputs fail again. Wait for Retry or an edit.
            return ReportFailure();
        }
        Preparing.LastRevision = submission.Revision;
        return Status.State == Progress::Pending ? Progress::Pending : Wait(WorldDataPublicationWait::Transfers);
    }
    const bool isWaitingComplete = Waiting.Id != 0 && Waiting.CapturedCount == GetStreamCount();
    // A complete submission replaces what waits. An incomplete one never delays a complete one, and it keeps its
    // revision until every stream has published it, so extraction jobs cannot postpone it forever.
    if (isComplete == true || Waiting.Id == 0 ||
        (isWaitingComplete == false && IsUnreachable(submission.Records) == true))
    {
        StartWaiting(submission.Revision, scene);
    }
    usize failed = 0;
    bool isGathered = TryGather(submission.Records, failed);
    if (isGathered == true && Waiting.Revision < submission.Revision && TryFreeze() == true)
    {
        // An older revision is complete. Gather this one now, because the next extraction job may represent it.
        StartWaiting(submission.Revision, scene);
        isGathered = TryGather(submission.Records, failed);
    }
    if (isGathered == false)
    {
        Waiting = {};
        return Reject(WorldDataPublicationCause::HostMemory, failed);
    }
    if (Preparing.Id != 0 && Preparing.HasFailed() == false)
    {
        return Status.State == Progress::Pending ? Progress::Pending : Wait(WorldDataPublicationWait::Transfers);
    }
    return Waiting.CapturedCount == GetStreamCount() ? Wait(WorldDataPublicationWait::Transfers)
                                                     : Wait(WorldDataPublicationWait::Records, FindMissingStream());
}

Progress WorldDataPublisher::State::Advance() noexcept
{
    if (IsLost == true)
    {
        return Progress::Blocked;
    }
    const RasterStatus polled = graphics::rhi::PollLifetime(Context.Device);
    if (polled == RasterStatus::DeviceLost || polled == RasterStatus::InvalidHandle)
    {
        return Lose();
    }
    Context.Pool->Sweep();
    Preparing.Polls += Preparing.Id != 0 ? 1 : 0;
    Waiting.Polls += Waiting.Id != 0 ? 1 : 0;
    (void)TryFreeze();
    // Publish what is complete, then start the submission that waited behind it.
    while (Preparing.Id != 0)
    {
        if (Preparing.HasFailed() == true)
        {
            return ReportFailure();
        }
        Progress progress = Prepare();
        if (progress == Progress::Ready)
        {
            progress = Publish();
        }
        if (progress != Progress::Ready)
        {
            return progress;
        }
        (void)TryFreeze();
    }
    return Settle();
}

WorldDataPublisher::WorldDataPublisher() noexcept = default;

WorldDataPublisher::~WorldDataPublisher() noexcept
{
    if (mState.Get() != nullptr)
    {
        for (PublicationStream& stream : mState->Streams)
        {
            stream.Release(mState->Context);
        }
    }
}

namespace
{
/// Read a device's limits and create its buffer pool.
[[nodiscard]] RasterStatus PrepareContext(graphics::rhi::DeviceHandle device,
                                          const WorldDataPublisherDescription& description,
                                          internal::UploadContext& outContext) noexcept
{
    graphics::rhi::LifetimeCapabilities lifetime;
    RasterStatus status = graphics::rhi::GetLifetimeCapabilities(device, lifetime);
    if (status != RasterStatus::Ready)
    {
        return status;
    }
    graphics::rhi::ComputeCapabilities compute;
    status = graphics::rhi::GetComputeCapabilities(device, compute);
    if (status != RasterStatus::Ready)
    {
        return status;
    }
    // Retired buffers that snapshots pin need entries beside the current ones.
    const usize entryCount = description.StreamCount * description.BackingsPerStream * 2;
    foundation::SharedPtr<internal::BufferPool> pool;
    if (foundation::TryMakeShared(foundation::GetSystemAllocationDomain(), pool, device) !=
            foundation::OwnershipStatus::Ok ||
        pool->TryReserve(entryCount) == false)
    {
        return RasterStatus::OutOfMemory;
    }
    outContext.Device = device;
    outContext.Pool = foundation::Move(pool);
    outContext.Description = description;
    outContext.TransferBytes = lifetime.TransferBytes;
    outContext.MaxStorageBytes = compute.MaxStorageRange;
    return RasterStatus::Ready;
}
} // namespace

RasterStatus WorldDataPublisher::Initialize(graphics::rhi::DeviceHandle device,
                                            const WorldDataPublisherDescription& description) noexcept
{
    if (description.StreamCount == 0 || description.StreamCount > MAX_DECLARATIONS ||
        description.BackingsPerStream < MIN_BACKINGS_PER_STREAM ||
        description.BackingsPerStream > MAX_BACKINGS_PER_STREAM || description.MaxTransfers == 0 ||
        description.MaxBufferBytes == 0)
    {
        return RasterStatus::InvalidDescription;
    }
    foundation::core::UniquePtr<State> state;
    state.Reset(new (std::nothrow) State);
    if (state.Get() == nullptr)
    {
        return RasterStatus::OutOfMemory;
    }
    const RasterStatus status = PrepareContext(device, description, state->Context);
    if (status != RasterStatus::Ready)
    {
        return status;
    }
    state->Status = { .State = Progress::Pending, .Wait = WorldDataPublicationWait::Records };
    if (mState.Get() != nullptr)
    {
        for (PublicationStream& stream : mState->Streams)
        {
            stream.Release(mState->Context);
        }
    }
    mState = foundation::Move(state);
    return RasterStatus::Ready;
}

RasterStatus WorldDataPublisher::Restore(graphics::rhi::DeviceHandle device) noexcept
{
    if (mState.Get() == nullptr || mState->IsLost == false)
    {
        return RasterStatus::InvalidState;
    }
    const RasterStatus status = PrepareContext(device, mState->Context.Description, mState->Context);
    if (status == RasterStatus::Ready)
    {
        mState->IsLost = false;
        mState->Status = { .State = Progress::Pending, .Wait = WorldDataPublicationWait::Records };
    }
    return status;
}

Progress WorldDataPublisher::Submit(const WorldDataSubmission& submission) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Progress::Inactive;
    }
    return mState->IsLost == true ? Progress::Blocked : mState->Submit(submission);
}

Progress WorldDataPublisher::Advance() noexcept
{
    return mState.Get() == nullptr ? Progress::Inactive : mState->Advance();
}

WorldDataPreparation WorldDataPublisher::GetPreparation() const noexcept
{
    WorldDataPreparation preparation;
    if (mState.Get() == nullptr || mState->Preparing.Id == 0 || mState->Preparing.HasFailed() == true)
    {
        return preparation;
    }
    preparation.Id = mState->Preparing.Id;
    preparation.Revision = mState->Preparing.Revision;
    for (usize i = 0; i < WORLD_SCENE_INPUT_COUNT; ++i)
    {
        preparation.IsMissing[i] = mState->IsRequired(i) == true && mState->Preparing.Scene[i].Version == 0;
    }
    return preparation;
}

Progress
WorldDataPublisher::CompleteSceneInput(uint64 id, WorldSceneInput input, const WorldSceneInputVersion& version) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Progress::Inactive;
    }
    const usize index = static_cast<usize>(input);
    Candidate& preparing = mState->Preparing;
    if (id == 0 || preparing.Id != id || preparing.HasFailed() == true)
    {
        return Progress::Stale;
    }
    if (index >= WORLD_SCENE_INPUT_COUNT || version.Version == 0 || preparing.Scene[index].Version != 0 ||
        Represents(version.FirstRevision, version.LastRevision, preparing.Revision) == false)
    {
        return Progress::Denied;
    }
    preparing.Scene[index] = version;
    return Progress::Ready;
}

Progress WorldDataPublisher::FailSceneInput(uint64 id, WorldSceneInput input) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Progress::Inactive;
    }
    const usize index = static_cast<usize>(input);
    Candidate& preparing = mState->Preparing;
    if (id == 0 || preparing.Id != id || preparing.HasFailed() == true)
    {
        return Progress::Stale;
    }
    if (index >= WORLD_SCENE_INPUT_COUNT || preparing.Scene[index].Version != 0)
    {
        return Progress::Denied;
    }
    (void)mState->Fail(WorldDataPublicationCause::SceneInput, MAX_DECLARATIONS);
    return Progress::Ready;
}

void WorldDataPublisher::Cancel() noexcept
{
    if (mState.Get() == nullptr || mState->IsLost == true)
    {
        return;
    }
    State& state = *mState;
    state.Context.Counters.Cancellations += state.Preparing.Id != 0 || state.Waiting.Id != 0 ? 1 : 0;
    state.DropPreparing();
    state.Waiting = {};
    state.Rejection = {};
    (void)state.Settle();
}

Progress WorldDataPublisher::Retry() noexcept
{
    if (mState.Get() == nullptr)
    {
        return Progress::Inactive;
    }
    State& state = *mState;
    if (state.IsLost == true || state.IsRejected() == true)
    {
        return Progress::Blocked;
    }
    if (state.Preparing.HasFailed() == false)
    {
        return state.Status.State;
    }
    state.Preparing.Failure = {};
    return state.Wait(WorldDataPublicationWait::Transfers);
}

foundation::SharedPtr<const WorldDataSnapshot> WorldDataPublisher::GetSnapshot() const noexcept
{
    return mState.Get() == nullptr ? foundation::SharedPtr<const WorldDataSnapshot>{} : mState->Drawable;
}

uint64 WorldDataPublisher::GetRepresentedRevision() const noexcept
{
    return mState.Get() == nullptr ? 0 : mState->RepresentedRevision;
}

WorldDataPublicationStatus WorldDataPublisher::GetStatus() const noexcept
{
    return mState.Get() == nullptr ? WorldDataPublicationStatus{} : mState->Status;
}

WorldDataPublicationCounters WorldDataPublisher::GetCounters() const noexcept
{
    return mState.Get() == nullptr ? WorldDataPublicationCounters{} : mState->Context.Counters;
}

uint64 WorldDataPublisher::GetResidentBytes() const noexcept
{
    return mState.Get() == nullptr ? 0 : mState->Context.Pool->GetResidentBytes();
}
} // namespace ludus::runtime::world_data
