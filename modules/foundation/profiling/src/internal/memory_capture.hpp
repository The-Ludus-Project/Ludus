#pragma once

#include <ludus/foundation/profiling/memory_capture.hpp>

#include "internal/observation.hpp"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/strings/static_string.hpp>

namespace ludus::foundation::profiling::internal
{
using SiteText = StaticString<MAX_MEMORY_ACTIVITY_SITE_TEXT_BYTES>;

struct SiteDefinition
{
    SiteText SourcePath;
    SiteText Function;
    SiteText Module;
    uint32 Line = 0;
};

struct CapturedDomain
{
    RegisteredAllocationDomain Definition;
    AllocationStatistics Begin;
    AllocationStatistics End;
};

using CheckpointName = StaticString<MAX_MEMORY_CHECKPOINT_NAME_BYTES>;

enum class CheckpointValidity : uint8
{
    Exact,
    TableLost,
    InvalidCounters,
    CounterMismatch,
};

struct CheckpointDomain
{
    AllocationStatistics Counters;
    CheckpointValidity Validity;
};

struct MemoryCheckpoint
{
    CheckpointName Name;
    AllocationOwner Owner;
    MemoryCheckpointExpectation Expectation;
    uint64 Ticks;
    uint64 Sequence;
    memory_internal::ActivityLoss TableLoss;
    usize EntryCount;
    StaticArray<CheckpointDomain, MAX_ALLOCATION_DOMAINS> Domains;
    StaticArray<memory_internal::ActivityEvent, memory_internal::MAX_LIVE_ENTRIES> Entries;
};

[[nodiscard]] bool SampleMemoryCheckpoint(const memory_internal::Observation& recorder,
                                          memory_internal::DomainSelection selection,
                                          BorrowedView<const CapturedDomain> domains,
                                          memory_internal::DomainSelection& inoutMismatchedDomains,
                                          MemoryCheckpoint& outCheckpoint) noexcept;

struct SealedMemoryCapture
{
    MemoryCaptureId Capture;
    uint64 BeginTicks;
    uint64 EndTicks;
    usize Slots;
    usize ToolingBytes;
    BorrowedView<const CapturedDomain> Domains;
    BorrowedView<const SiteDefinition> Sites;
    const memory_internal::ActivityJournal& Journal;
    uint64 LedgerEpoch;
    uint64 LedgerBeginTicks;
    memory_internal::DomainSelection LedgerSelection;
    BorrowedView<const MemoryCheckpoint> Checkpoints;
};

[[nodiscard]] bool
WriteMemoryArtifact(const SealedMemoryCapture& capture, MemoryArtifactWriter writer, void* contextOrNull) noexcept;
} // namespace ludus::foundation::profiling::internal
