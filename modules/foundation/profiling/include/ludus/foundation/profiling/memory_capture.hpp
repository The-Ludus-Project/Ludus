#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/memory/allocation_statistics.hpp>

namespace ludus::foundation::profiling
{
/// Outcome of a cold memory capture control or site registration.
enum class MemoryCaptureStatus : uint8
{
    Ok,               ///< The requested operation succeeded.
    InvalidInput,     ///< Repair the definition, limits, domain selection, or sink.
    Busy,             ///< End the active capture or release the retained capture before retrying.
    UnknownCapture,   ///< The ID does not name the retained capture.
    WrongState,       ///< The operation requires an active or sealed capture as documented.
    StorageExhausted, ///< Recorder allocation, definition/checkpoint capacity, or identity space was exhausted.
    Incomplete,       ///< A checkpoint or seal was retained with invalid data or reduced history.
    WriteFailed,      ///< The sink rejected bytes. The sealed capture can be exported again.
    UnprovenBaseline, ///< Selected ownership could not be proven. Establish a fresh, valid empty ledger.
};

/// Opaque process-local capture identity. Zero is never issued.
using MemoryCaptureId = uint64;

/// Maximum distinct process-lifetime site definitions.
inline constexpr usize MAX_MEMORY_ACTIVITY_SITES = 256;
/// Maximum UTF-8 bytes in each site text field.
inline constexpr usize MAX_MEMORY_ACTIVITY_SITE_TEXT_BYTES = 191;

/// Borrowed site definition copied at registration. All text is counted UTF-8 with no NUL bytes.
struct MemorySiteDefinition final
{
    BorrowedView<const char> SourcePath; ///< Build-relative source path, using '/' separators.
    BorrowedView<const char> Function;   ///< Source function name.
    BorrowedView<const char> Module;     ///< Build/module identity supplied by the consumer.
    uint32 Line = 0;                     ///< One-based source line.
};

/// @brief Registers a site outside allocation hooks.
/// @param definition Text remains alive until this call returns. Equal definitions reuse an ID.
/// @param outSite Receives a process-local ID on success; unchanged otherwise.
/// @return Ok, InvalidInput, Busy while a capture is active or a ledger is attached, or StorageExhausted.
/// @pre Serialize all site registrations and capture controls in the owning coordinator.
[[nodiscard]] MemoryCaptureStatus RegisterMemorySite(const MemorySiteDefinition& definition,
                                                     AllocationSiteId& outSite) noexcept;

/// Fixed coverage and logical recorder limits selected before producers are resumed.
struct MemoryActivityConfig final
{
    BorrowedView<const AllocationDomainId> Domains; ///< Nonempty set of distinct registered domain IDs.
    usize LiveSlots = 0; ///< Table slots; zero selects the full SDK capacity. Otherwise at least two.
    usize Events = 0;    ///< Journal records; zero selects the full SDK capacity.
};

/// @brief Appends bytes from a sealed artifact to a consumer-owned sink.
/// Bytes are valid only during the call. Return false to stop the export. Do not reenter capture controls.
using MemoryArtifactWriter = bool (*)(void* contextOrNull, BorrowedView<const char> bytes) noexcept;

/// @brief Starts one Activity capture and samples its starting counters.
/// @param config Coverage and limits; the domain view is copied during the call.
/// @param outCapture Receives a fresh ID on success; unchanged on failure.
/// @return Ok, InvalidInput, Busy, or StorageExhausted.
/// @pre The owner has stopped admission and joined every whole operation on the selected domains,
/// including backend calls. Keep them quiescent during the call, then resume via synchronization.
/// All capture/site controls are serialized by the owner. Activity begins with an unproven ownership baseline and
/// requires the continuous ledger to be detached.
[[nodiscard]] MemoryCaptureStatus BeginMemoryCapture(const MemoryActivityConfig& config,
                                                     MemoryCaptureId& outCapture) noexcept;

/// Domains to observe continuously from a proven empty boundary.
struct MemoryLedgerConfig final
{
    BorrowedView<const AllocationDomainId> Domains; ///< Nonempty set of distinct registered domain IDs.
    usize LiveSlots = 0; ///< Table slots; zero selects the SDK capacity. At most half are occupied.
};

/// @brief Starts continuous ownership observation, independent of any capture.
/// @param config The domain set, copied during this call, and the live table limit.
/// @return Ok, Busy, InvalidInput, UnprovenBaseline if any domain is nonempty or has invalid counters,
/// or StorageExhausted. Failure publishes no routes.
/// @pre Stop admission and join all whole operations on the selected domains, including backend calls.
/// Keep them quiescent during the call. Resume via synchronization. Serialize all controls.
/// Register allocation sites before starting the ledger. No Activity capture may be retained.
[[nodiscard]] MemoryCaptureStatus StartMemoryLedger(const MemoryLedgerConfig& config) noexcept;

/// @brief Detaches and discards the continuous ledger and its proof.
/// @return Ok, WrongState if there is no ledger, or Busy while a capture is active or a ledger is attached.
/// @pre Reestablish the safe point over every attached domain. Serialize all controls.
/// Retire the ledger before teardown. An independently retained sealed capture remains exportable.
[[nodiscard]] MemoryCaptureStatus StopMemoryLedger() noexcept;

/// Selects a subset of the continuous ledger for a Complete capture.
struct MemoryCompleteCaptureConfig final
{
    BorrowedView<const AllocationDomainId> Domains; ///< Nonempty set of distinct IDs in the attached ledger.
    usize Events = 0;                               ///< Journal records; zero selects the SDK capacity.
};

/// Identity of a checkpoint within one capture. Zero is never issued.
using MemoryCheckpointId = uint32;

/// Maximum checkpoints in a Complete capture, including its initial and terminal snapshots.
inline constexpr usize MAX_MEMORY_CHECKPOINTS = 8;

/// Maximum UTF-8 bytes in a checkpoint name.
inline constexpr usize MAX_MEMORY_CHECKPOINT_NAME_BYTES = 191;

/// What the caller expects at a named checkpoint.
enum class MemoryCheckpointExpectation : uint8
{
    Observe,       ///< Record the boundary without asserting an owner lifetime policy.
    OwnerReleased, ///< The named owner generation should have released its allocations.
};

/// Description of a named boundary in a Complete capture.
struct MemoryCheckpointDefinition final
{
    BorrowedView<const char> Name; ///< Nonempty counted UTF-8, copied during the call.
    AllocationOwner Owner;         ///< Scoped owner and generation, or the zero pair for a general observation.
    MemoryCheckpointExpectation Expectation = MemoryCheckpointExpectation::Observe; ///< Lifecycle interpretation.
};

/// @brief Opens a Complete capture and retains an initial snapshot of its selected domains.
/// @param config Coverage and journal limit. The domain view is copied during this call.
/// @param outCapture Fresh capture ID on success, unchanged otherwise.
/// @return Ok, Busy, InvalidInput, UnprovenBaseline without a valid ledger, or StorageExhausted.
/// @pre Reestablish the ledger safe point over every attached domain, including those omitted by this capture.
/// Serialize all controls and resume producers via synchronization after returning.
[[nodiscard]] MemoryCaptureStatus BeginCompleteMemoryCapture(const MemoryCompleteCaptureConfig& config,
                                                             MemoryCaptureId& outCapture) noexcept;

/// @brief Retains an immutable checkpoint at the current ledger boundary.
/// @param capture Active Complete capture ID.
/// @param definition Checkpoint name, owner and expectation.
/// @param outCheckpoint ID when a checkpoint is retained (Ok or Incomplete), unchanged otherwise.
/// @return Ok for exact snapshots or Incomplete when one or more domains are invalid. Journal-only loss
/// does not invalidate a snapshot. InvalidInput, UnknownCapture, WrongState and StorageExhausted publish nothing.
/// @pre Reestablish the safe point over every attached domain. Serialize all controls.
[[nodiscard]] MemoryCaptureStatus TakeMemoryCheckpoint(MemoryCaptureId capture,
                                                       const MemoryCheckpointDefinition& definition,
                                                       MemoryCheckpointId& outCheckpoint) noexcept;

/// @brief Detaches the journal and seals the capture with final counters. Complete retains a terminal checkpoint.
/// @param capture The active ID returned by BeginMemoryCapture.
/// @return Ok or Incomplete on a successful seal, or UnknownCapture or WrongState.
/// @pre Reestablish the whole-operation safe point used to begin the capture, including every attached ledger domain.
/// Serialize with other controls. Resume producers via synchronization after returning.
[[nodiscard]] MemoryCaptureStatus EndMemoryCapture(MemoryCaptureId capture) noexcept;

/// @brief Streams the versioned JSON artifact from sealed storage, without reattaching the recorder.
/// @param capture Sealed ID.
/// @param writer Non-null sink; called with bounded chunks. The caller handles open, close and commit errors.
/// @param contextOrNull Borrowed sink state, passed through unchanged.
/// @return Ok, UnknownCapture, WrongState, InvalidInput, or WriteFailed.
/// On failure the sink can contain a partial artifact and the sealed session is retained for retry.
/// @pre Serialize with other capture/site controls.
[[nodiscard]] MemoryCaptureStatus
ExportMemoryCapture(MemoryCaptureId capture, MemoryArtifactWriter writer, void* contextOrNull) noexcept;

/// @brief Discards a sealed capture and frees its storage.
/// @param capture Sealed ID. ID values are never reused within the process.
/// @return Ok, UnknownCapture, or WrongState when still active.
/// @pre Serialize with other capture/site controls. End and release before module or process teardown.
[[nodiscard]] MemoryCaptureStatus ReleaseMemoryCapture(MemoryCaptureId capture) noexcept;
} // namespace ludus::foundation::profiling
