#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>

#include <ludus/graphics/rhi/rhi.h>
#include <ludus/runtime/render_variables/schedule.hpp>
#include <ludus/runtime/world_data/session.hpp>
#include <ludus/runtime/world_data_publication/snapshot.hpp>

#include <string_view>

namespace ludus::runtime::world_data
{
/// Fewest buffers a stream needs: one for the drawable snapshot and one to write.
inline constexpr usize MIN_BACKINGS_PER_STREAM = 2;
/// Most buffers a stream may own.
inline constexpr usize MAX_BACKINGS_PER_STREAM = 8;
/// Default buffers per stream: one drawable, one that the GPU may still read and one to write.
inline constexpr usize DEFAULT_BACKINGS_PER_STREAM = 3;
/// Default budget for all buffers of a publisher.
inline constexpr uint64 DEFAULT_WORLD_DATA_BUFFER_BYTES = uint64{64} * 1024 * 1024;
/// Default unchanged bytes that a transfer may repeat to avoid another transfer.
inline constexpr usize DEFAULT_WORLD_DATA_MERGE_BYTES = usize{64} * 1024;

/// Bounds of one publisher.
struct WorldDataPublisherDescription final
{
    /// Record arrays per submission, 1 to MAX_DECLARATIONS.
    usize StreamCount = 0;
    /// Buffers per stream, MIN_BACKINGS_PER_STREAM to MAX_BACKINGS_PER_STREAM. Each version
    /// that a view or capture still owns pins one, so add one per capture and per older version that views hold.
    usize BackingsPerStream = DEFAULT_BACKINGS_PER_STREAM;
    /// Transfers in flight at once, at least one. The device's upload ring is shared, so leave slots for others.
    usize MaxTransfers = 2;
    /// Budget in bytes for every buffer, including the ones that snapshots pin.
    uint64 MaxBufferBytes = DEFAULT_WORLD_DATA_BUFFER_BYTES;
    /// Changed ranges at most this many bytes apart share a transfer. Transfers into one buffer run one after
    /// another, so a larger value trades bytes for latency.
    usize MergeBytes = DEFAULT_WORLD_DATA_MERGE_BYTES;
    /// Whether a snapshot waits for each WorldSceneInput. Turn off an input that no graph reads.
    foundation::StaticArray<bool, WORLD_SCENE_INPUT_COUNT> IsSceneInputRequired{{true, true, true}};
    /// Upload every active row of a changed stream, for comparison with incremental uploads.
    bool ShouldUploadInFull = false;
};

/// One World revision to publish. Views are borrowed for the Submit call only.
struct WorldDataSubmission final
{
    /// Committed World revision, normally WorldDataSession::GetRevision after Present.
    uint64 Revision = 0;
    /// WorldDataSession::GetRecords of each declaration, in declaration order.
    // Designated initializers may leave this out, which -Wmissing-designated-field-initializers otherwise reports.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    BorrowedView<const WorldDataRecords> Records{};
    /// One entry per WorldSceneInput, in enum order. Version zero reports the input later. Leave the view empty
    /// when no input is ready.
    // Designated initializers may leave this out, which -Wmissing-designated-field-initializers otherwise reports.
    // NOLINTNEXTLINE(readability-redundant-member-init)
    BorrowedView<const WorldSceneInputVersion> SceneInputs{};
};

/// Why a publication failed.
enum class WorldDataPublicationCause : uint8
{
    None,           ///< Nothing failed.
    InvalidRecords, ///< The records do not match their stride, identities or capacity. Pass them unmodified.
    Limit,          ///< A buffer would exceed the device's storage range. Narrow the selection.
    Budget,         ///< A buffer would exceed MaxBufferBytes. Raise it or narrow the selection.
    DeviceMemory,   ///< The device rejected the allocation. Free memory, then Retry.
    HostMemory,     ///< Host memory is exhausted. Free memory, then submit again.
    Transfer,       ///< The device rejected or failed an upload. Retry.
    SceneInput,     ///< The host reported a failed scene input. Repair it, then submit again.
    DeviceLost,     ///< The device is gone. Call Restore with a new one.
};

/// What a pending publication waits for.
enum class WorldDataPublicationWait : uint8
{
    Nothing,       ///< Nothing is pending.
    Records,       ///< A stream's extraction job has not published this revision.
    SceneInputs,   ///< The host still prepares a required scene input.
    Transfers,     ///< An upload is in flight.
    TransferSlots, ///< The upload ring is in use.
    Backings,      ///< Views, captures or the GPU still use every buffer that could be written.
};

/// State of the newest work.
struct WorldDataPublicationStatus final
{
    /// Ready, Pending, Blocked after a failure, or Inactive.
    variables::Progress State = variables::Progress::Inactive;
    /// Reason for Pending.
    WorldDataPublicationWait Wait = WorldDataPublicationWait::Nothing;
    /// Reason for Blocked.
    WorldDataPublicationCause Cause = WorldDataPublicationCause::None;
    /// Stream that waits or failed. MAX_DECLARATIONS when no stream is involved.
    usize Stream = MAX_DECLARATIONS;
    /// Bytes that a rejected buffer needs, or zero.
    uint64 RequiredBytes = 0;
    /// Bytes that the exceeded bound allows, or zero.
    uint64 AllowedBytes = 0;
    /// Cause and next step. Static text, empty unless Blocked.
    std::string_view Message = "";
};

/// Scene inputs that the current preparation still needs.
struct WorldDataPreparation final
{
    /// Identity to pass to CompleteSceneInput or FailSceneInput. Zero when nothing is preparing.
    uint64 Id = 0;
    /// World revision to prepare the inputs for.
    uint64 Revision = 0;
    /// Required inputs that the host has not reported.
    foundation::StaticArray<bool, WORLD_SCENE_INPUT_COUNT> IsMissing{};
};

/// Work since Initialize. Compare two reads to measure one boundary.
struct WorldDataPublicationCounters final
{
    uint64 Submissions = 0;            ///< Accepted Submit calls.
    uint64 Reused = 0;                 ///< Submissions that the drawable snapshot already represents.
    uint64 Coalesced = 0;              ///< Pending submissions replaced by a newer one before they were prepared.
    uint64 Publications = 0;           ///< Published snapshots.
    uint64 Cancellations = 0;          ///< Preparations dropped by Cancel or by another World activation.
    uint64 Failures = 0;               ///< Failed preparations and rejected submissions.
    uint64 UploadBytes = 0;            ///< Bytes written, including initial contents of new buffers.
    uint64 FullBytes = 0;              ///< Bytes that full uploads of the same published streams write.
    uint64 FullUploads = 0;            ///< Published streams written completely.
    uint64 PatchUploads = 0;           ///< Published streams written in part.
    uint64 ReusedStreams = 0;          ///< Published streams that needed no upload.
    uint64 Transfers = 0;              ///< Transfers accepted by the upload ring.
    uint64 CreatedBuffers = 0;         ///< Buffers allocated.
    uint64 TransferSlotWaits = 0;      ///< Polls that found the upload ring in use.
    uint64 BackingWaits = 0;           ///< Polls that found no writable buffer.
    uint64 LastLatencyPolls = 0;       ///< Advance calls from submission to publication of the last snapshot.
    uint64 MaxLatencyPolls = 0;        ///< Largest LastLatencyPolls.
    uint64 LastLatencyNanoseconds = 0; ///< Time from submission to publication of the last snapshot.
    uint64 MaxLatencyNanoseconds = 0;  ///< Largest LastLatencyNanoseconds.
};

/// Publishes World Data to the GPU as complete snapshots while earlier frames still read older ones.
///
/// Each presentation, between frames: call WorldDataSession::Present, Submit the records, then Advance. Views draw
/// GetSnapshot, which stays the last complete one while a replacement is pending or failed. At most two submissions
/// are held: one that is being prepared, which always finishes, and the newest one, which later submissions replace.
/// The publisher polls and never waits for the device. Use the device owner thread, and call every member that
/// changes state between frames, because the device refuses to return an upload while a frame is open.
class WorldDataPublisher final
{
public:
    /// Construct an inactive publisher without allocating.
    WorldDataPublisher() noexcept;
    /// Cancel uploads and release the buffers. Snapshots that are still owned stay drawable; the last one of them
    /// must then be released between frames.
    ~WorldDataPublisher() noexcept;
    /// Publishers own their buffers.
    WorldDataPublisher(const WorldDataPublisher&) = delete;
    /// Publishers own their buffers.
    WorldDataPublisher& operator=(const WorldDataPublisher&) = delete;

    /// Start publishing on a device, replacing any earlier state.
    /// @param device Ready device with compute storage. It must outlive the publisher or be reported lost.
    /// @param description Bounds. MaxBufferBytes is checked as buffers grow.
    /// @return Ready, InvalidDescription for an unusable bound, OutOfMemory, or the device's status. A failure keeps
    /// the previous state.
    [[nodiscard]] graphics::rhi::RasterStatus Initialize(graphics::rhi::DeviceHandle device,
                                                         const WorldDataPublisherDescription& description) noexcept;
    /// Continue on a new device after DeviceLost. Snapshots of the lost device cannot be drawn. The next Submit
    /// uploads everything again.
    /// @param device Ready replacement.
    /// @return As Initialize. Counters are kept.
    [[nodiscard]] graphics::rhi::RasterStatus Restore(graphics::rhi::DeviceHandle device) noexcept;

    /// Hold one World revision for publication. Copies what it needs and issues no GPU work.
    /// Submit after every Present, also when nothing changed: a skipped version costs a full upload later.
    /// @param submission Records and the scene inputs that are already known.
    /// @return Ready when the drawable snapshot already represents the revision, Pending when it will be published,
    /// Blocked when it was rejected (see GetStatus), Denied for a malformed submission or a decreasing revision
    /// within an activation, or Inactive.
    [[nodiscard]] variables::Progress Submit(const WorldDataSubmission& submission) noexcept;
    /// Poll uploads, start the next ones and publish a complete snapshot. Call between frames.
    /// @return Ready when the newest submission is drawable, Pending, Blocked or Inactive.
    [[nodiscard]] variables::Progress Advance() noexcept;

    /// Read which scene inputs the preparing snapshot needs. Start costly work from this, not from Submit, because a
    /// waiting submission can still be replaced.
    [[nodiscard]] WorldDataPreparation GetPreparation() const noexcept;
    /// Report a prepared scene input.
    /// @param id WorldDataPreparation::Id.
    /// @param input Prepared input.
    /// @param version Nonzero version that represents the preparation's revision.
    /// @return Ready, Stale for a finished, cancelled or replaced preparation, Denied for a version that does not
    /// represent the revision or an input that was already reported, or Inactive.
    [[nodiscard]] variables::Progress
    CompleteSceneInput(uint64 id, WorldSceneInput input, const WorldSceneInputVersion& version) noexcept;
    /// Report that a scene input cannot be prepared. The drawable snapshot stays, and a newer submission replaces
    /// the failed one.
    /// @param id WorldDataPreparation::Id.
    /// @param input Failed input.
    /// @return Ready, Stale as in CompleteSceneInput, Denied for an input that was already reported, or Inactive.
    [[nodiscard]] variables::Progress FailSceneInput(uint64 id, WorldSceneInput input) noexcept;

    /// Drop the preparing and waiting submissions and keep the drawable snapshot. Accepted transfers finish on the
    /// device, and their buffers are written again before reuse.
    void Cancel() noexcept;
    /// Prepare a failed submission again.
    /// @return Pending, Ready when nothing failed, Blocked after a rejected submission or a lost device, or Inactive.
    [[nodiscard]] variables::Progress Retry() noexcept;

    /// Last complete snapshot, or null before the first publication and after a lost device. Take one owner per view
    /// and per capture.
    [[nodiscard]] foundation::SharedPtr<const WorldDataSnapshot> GetSnapshot() const noexcept;
    /// Newest World revision that the drawable snapshot represents, at least its own revision. Zero without one.
    [[nodiscard]] uint64 GetRepresentedRevision() const noexcept;
    /// State of the newest work after the last call.
    [[nodiscard]] WorldDataPublicationStatus GetStatus() const noexcept;
    /// Work since Initialize.
    [[nodiscard]] WorldDataPublicationCounters GetCounters() const noexcept;
    /// Bytes of all buffers, including retired ones that snapshots still pin.
    [[nodiscard]] uint64 GetResidentBytes() const noexcept;

private:
    /// @cond INTERNAL
    struct State;
    foundation::core::UniquePtr<State> mState;
    /// @endcond
};
} // namespace ludus::runtime::world_data
