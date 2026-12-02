#include <ludus/foundation/profiling/memory_capture.hpp>

#include "internal/memory_capture.hpp"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/memory/owned_object.hpp>
#include <ludus/foundation/profiling/clock.hpp>
#include <ludus/foundation/strings/utf8.hpp>
#include <ludus/foundation/threading/thread.hpp>

#include <string_view>

namespace ludus::foundation::profiling
{
namespace
{
using internal::CapturedDomain;
using internal::CheckpointName;
using internal::MemoryCheckpoint;
using internal::SiteDefinition;
using memory_internal::ActivityJournal;
using memory_internal::ActivityLoss;
using memory_internal::DomainSelection;
using memory_internal::GetDomainBit;
using memory_internal::Observation;
using memory_internal::ObservationConfig;

using CapturedDomains = StaticArray<CapturedDomain, MAX_ALLOCATION_DOMAINS>;
using ObserverOwner = UniquePtr<Observation, DomainDeleter<Observation>>;
using CheckpointStorage = StaticArray<MemoryCheckpoint, MAX_MEMORY_CHECKPOINTS>;
using CheckpointOwner = UniquePtr<CheckpointStorage, DomainDeleter<CheckpointStorage>>;

constexpr uint64 LAST_ID = static_cast<uint64>(-1);
constexpr char INITIAL_NAME[] = "Capture begin";
constexpr char TERMINAL_NAME[] = "Capture end";

struct SessionConfig
{
    usize DomainCount;
    DomainSelection Selection;
    usize Slots;
    usize EventLimit;
};

struct CaptureSession
{
    ActivityJournal Journal;
    ObserverOwner ActivityRecorder;
    CheckpointOwner Checkpoints;
    CapturedDomains Domains{};
    MemoryCaptureId Capture = 0;
    uint64 LedgerEpoch = 0;
    uint64 LedgerBeginTicks = 0;
    DomainSelection LedgerSelection = 0;
    uint64 BeginTicks = 0;
    uint64 EndTicks = 0;
    usize Slots = 0;
    usize DomainCount = 0;
    usize CheckpointCount = 0;
    AllocationSiteId SiteCount = 0;
    bool isActive = true;
};

struct MemoryLedger
{
    ObserverOwner Recorder;
    CapturedDomains Domains{};
    DomainSelection Selection = 0;
    DomainSelection MismatchedDomains = 0;
    usize DomainCount = 0;
    usize Slots = 0;
    uint64 Epoch = 0;
    uint64 BeginTicks = 0;
};

memory_internal::ActivityMetadata ReadActivityMetadata() noexcept
{
    return {NowTicks(), threading::GetCallingThreadId().Value};
}

using SessionOwner = UniquePtr<CaptureSession, DomainDeleter<CaptureSession>>;
constinit SessionOwner gSession;
constinit MemoryLedger gLedger;
constinit uint64 gLastCapture = 0;
constinit StaticArray<SiteDefinition, MAX_MEMORY_ACTIVITY_SITES> gSites{};
constinit AllocationSiteId gSiteCount = 0;

template <usize Capacity>
bool TryCopyText(BorrowedView<const char> source, StaticString<Capacity>& outText) noexcept
{
    if (source.IsValid() == false || source.IsEmpty() == true || source.GetSize() > outText.GetCapacity())
    {
        return false;
    }
    Utf8View proof;
    usize errorOffset = 0;
    const std::string_view value(source.GetDataOrNull(), source.GetSize());
    return ValidateCString(value) == StringStatus::Ok && ValidateUtf8(value, proof, errorOffset) == StringStatus::Ok &&
           outText.TryAssign(value) == StringStatus::Ok;
}

bool AreSitesEqual(const SiteDefinition& left, const SiteDefinition& right) noexcept
{
    return left.Line == right.Line && left.SourcePath.GetView() == right.SourcePath.GetView() &&
           left.Function.GetView() == right.Function.GetView() && left.Module.GetView() == right.Module.GetView();
}

bool TryCopyDomains(BorrowedView<const AllocationDomainId> ids,
                    CapturedDomains& outDomains,
                    DomainSelection& outSelection) noexcept
{
    if (ids.IsValid() == false || ids.IsEmpty() == true || ids.GetSize() > MAX_ALLOCATION_DOMAINS)
    {
        return false;
    }
    DomainSelection selection = 0;
    for (usize index = 0; index < ids.GetSize(); ++index)
    {
        const AllocationDomainId id = ids[index];
        if (id == 0 || TryGetRegisteredAllocationDomain(id - 1, outDomains[index].Definition) == false)
        {
            return false;
        }
        const DomainSelection bit = GetDomainBit(id);
        if ((selection & bit) != 0 ||
            &memory_internal::GetCaptureStorageDomain() == outDomains[index].Definition.DomainOrNull)
        {
            return false;
        }
        selection |= bit;
    }
    outSelection = selection;
    return true;
}

CaptureSession* FindCaptureOrNull(MemoryCaptureId capture) noexcept
{
    CaptureSession* sessionOrNull = gSession.Get();
    return sessionOrNull != nullptr && sessionOrNull->Capture == capture ? sessionOrNull : nullptr;
}

void AttachDomains(const CapturedDomains& domains, usize count, Observation& inoutRecorder) noexcept
{
    for (usize index = 0; index < count; ++index)
    {
        const RegisteredAllocationDomain& definition = domains[index].Definition;
        Observation::Attach(*definition.DomainOrNull, definition.Id, inoutRecorder);
    }
}

void DetachDomains(const CapturedDomains& domains, usize count) noexcept
{
    for (usize index = 0; index < count; ++index)
    {
        Observation::Detach(*domains[index].Definition.DomainOrNull);
    }
}

bool HasProvenEmptyDomains(const CapturedDomains& domains, usize count) noexcept
{
    for (usize index = 0; index < count; ++index)
    {
        const AllocationStatistics counters = GetAllocationStatistics(*domains[index].Definition.DomainOrNull);
        if (counters.Validity != AccountingValidity::Valid || counters.LiveRequestedBytes != 0 ||
            counters.LiveBlocks != 0)
        {
            return false;
        }
    }
    return true;
}

bool TryCreateSession(const CapturedDomains& domains, const SessionConfig& config, SessionOwner& inoutSession) noexcept
{
    if (gLastCapture == LAST_ID ||
        TryCreateOwned(memory_internal::GetCaptureStorageDomain(), inoutSession) != OwnershipStatus::Ok)
    {
        return false;
    }
    inoutSession->Capture = gLastCapture + 1;
    inoutSession->Domains = domains;
    inoutSession->DomainCount = config.DomainCount;
    inoutSession->SiteCount = gSiteCount;
    inoutSession->Slots = config.Slots;
    inoutSession->Journal.Selection = config.Selection;
    inoutSession->Journal.Limit = config.EventLimit;
    return true;
}

bool CaptureLedgerCheckpoint(CaptureSession& inoutSession,
                             const CheckpointName& name,
                             AllocationOwner owner,
                             MemoryCheckpointExpectation expectation) noexcept
{
    MemoryCheckpoint& checkpoint = (*inoutSession.Checkpoints)[inoutSession.CheckpointCount++];
    checkpoint.Name = name;
    checkpoint.Owner = owner;
    checkpoint.Expectation = expectation;
    const Observation& recorder = *gLedger.Recorder;
    return internal::SampleMemoryCheckpoint(recorder,
                                            inoutSession.Journal.Selection,
                                            {inoutSession.Domains.GetData(), inoutSession.DomainCount},
                                            gLedger.MismatchedDomains,
                                            checkpoint);
}

bool CaptureEndpoint(CaptureSession& inoutSession, const char* name) noexcept
{
    CheckpointName storedName;
    (void)storedName.TryAssign(name);
    return CaptureLedgerCheckpoint(inoutSession, storedName, {}, MemoryCheckpointExpectation::Observe);
}

bool HasValidExpectation(const MemoryCheckpointDefinition& definition) noexcept
{
    const bool hasScopedOwner =
        definition.Owner.Id > PROCESS_LIFETIME_ALLOCATION_OWNER.Id && definition.Owner.Generation != 0;
    switch (definition.Expectation)
    {
        case MemoryCheckpointExpectation::Observe:
            return hasScopedOwner == true || (definition.Owner.Id == 0 && definition.Owner.Generation == 0);
        case MemoryCheckpointExpectation::OwnerReleased:
            return hasScopedOwner;
    }
    return false;
}
} // namespace

MemoryCaptureStatus RegisterMemorySite(const MemorySiteDefinition& definition, AllocationSiteId& outSite) noexcept
{
    const CaptureSession* sessionOrNull = gSession.Get();
    if (gLedger.Recorder.Get() != nullptr || (sessionOrNull != nullptr && sessionOrNull->isActive == true))
    {
        return MemoryCaptureStatus::Busy;
    }
    SiteDefinition candidate{};
    candidate.Line = definition.Line;
    if (definition.Line == 0 || TryCopyText(definition.SourcePath, candidate.SourcePath) == false ||
        TryCopyText(definition.Function, candidate.Function) == false ||
        TryCopyText(definition.Module, candidate.Module) == false)
    {
        return MemoryCaptureStatus::InvalidInput;
    }
    for (AllocationSiteId index = 0; index < gSiteCount; ++index)
    {
        if (AreSitesEqual(gSites[index], candidate) == true)
        {
            outSite = index + 1;
            return MemoryCaptureStatus::Ok;
        }
    }
    if (gSiteCount == MAX_MEMORY_ACTIVITY_SITES)
    {
        return MemoryCaptureStatus::StorageExhausted;
    }
    gSites[gSiteCount] = candidate;
    outSite = ++gSiteCount;
    return MemoryCaptureStatus::Ok;
}

MemoryCaptureStatus BeginMemoryCapture(const MemoryActivityConfig& config, MemoryCaptureId& outCapture) noexcept
{
    if (gSession.Get() != nullptr || gLedger.Recorder.Get() != nullptr)
    {
        return MemoryCaptureStatus::Busy;
    }
    const usize slots = config.LiveSlots == 0 ? memory_internal::MAX_ACTIVITY_LIVE_SLOTS : config.LiveSlots;
    const usize events = config.Events == 0 ? memory_internal::MAX_ACTIVITY_EVENTS : config.Events;
    CapturedDomains domains{};
    DomainSelection selection = 0;
    if (slots < 2 || slots > memory_internal::MAX_ACTIVITY_LIVE_SLOTS ||
        events > memory_internal::MAX_ACTIVITY_EVENTS || TryCopyDomains(config.Domains, domains, selection) == false)
    {
        return MemoryCaptureStatus::InvalidInput;
    }
    SessionOwner candidate;
    const ObservationConfig recorderConfig =
    {
        .LiveSlots = slots,
        .SiteCount = gSiteCount,
        .hasProvenBaseline = false,
    };
    const SessionConfig sessionConfig =
    {
        .DomainCount = config.Domains.GetSize(),
        .Selection = selection,
        .Slots = slots,
        .EventLimit = events,
    };
    if (TryCreateSession(domains, sessionConfig, candidate) == false ||
        TryCreateOwned(memory_internal::GetCaptureStorageDomain(),
                       candidate->ActivityRecorder,
                       recorderConfig,
                       ReadActivityMetadata) != OwnershipStatus::Ok)
    {
        return MemoryCaptureStatus::StorageExhausted;
    }
    candidate->BeginTicks = NowTicks();
    for (usize index = 0; index < candidate->DomainCount; ++index)
    {
        CapturedDomain& entry = candidate->Domains[index];
        entry.Begin = GetAllocationStatistics(*entry.Definition.DomainOrNull);
    }
    Observation& recorder = *candidate->ActivityRecorder;
    recorder.BeginJournal(candidate->Journal);
    AttachDomains(candidate->Domains, candidate->DomainCount, recorder);
    gSession = Move(candidate);
    outCapture = ++gLastCapture;
    return MemoryCaptureStatus::Ok;
}

MemoryCaptureStatus StartMemoryLedger(const MemoryLedgerConfig& config) noexcept
{
    if (gLedger.Recorder.Get() != nullptr || (gSession.Get() != nullptr && gSession->LedgerEpoch == 0))
    {
        return MemoryCaptureStatus::Busy;
    }
    const usize slots = config.LiveSlots == 0 ? memory_internal::MAX_ACTIVITY_LIVE_SLOTS : config.LiveSlots;
    CapturedDomains domains{};
    DomainSelection selection = 0;
    if (slots < 2 || slots > memory_internal::MAX_ACTIVITY_LIVE_SLOTS ||
        TryCopyDomains(config.Domains, domains, selection) == false)
    {
        return MemoryCaptureStatus::InvalidInput;
    }
    const usize count = config.Domains.GetSize();
    if (HasProvenEmptyDomains(domains, count) == false)
    {
        return MemoryCaptureStatus::UnprovenBaseline;
    }
    const ObservationConfig recorderConfig = { .LiveSlots = slots, .SiteCount = gSiteCount, .hasProvenBaseline = true };
    if (gLedger.Epoch == LAST_ID || TryCreateOwned(memory_internal::GetCaptureStorageDomain(),
                                                   gLedger.Recorder,
                                                   recorderConfig,
                                                   ReadActivityMetadata) != OwnershipStatus::Ok)
    {
        return MemoryCaptureStatus::StorageExhausted;
    }
    gLedger.Domains = domains;
    gLedger.DomainCount = count;
    gLedger.Selection = selection;
    gLedger.MismatchedDomains = 0;
    gLedger.Slots = slots;
    ++gLedger.Epoch;
    gLedger.BeginTicks = NowTicks();
    AttachDomains(domains, count, *gLedger.Recorder);
    return MemoryCaptureStatus::Ok;
}

MemoryCaptureStatus StopMemoryLedger() noexcept
{
    if (gLedger.Recorder.Get() == nullptr)
    {
        return MemoryCaptureStatus::WrongState;
    }
    if (gSession.Get() != nullptr && gSession->isActive == true)
    {
        return MemoryCaptureStatus::Busy;
    }
    DetachDomains(gLedger.Domains, gLedger.DomainCount);
    gLedger.Recorder.Reset();
    return MemoryCaptureStatus::Ok;
}

MemoryCaptureStatus BeginCompleteMemoryCapture(const MemoryCompleteCaptureConfig& config,
                                               MemoryCaptureId& outCapture) noexcept
{
    if (gSession.Get() != nullptr)
    {
        return MemoryCaptureStatus::Busy;
    }
    const usize events = config.Events == 0 ? memory_internal::MAX_ACTIVITY_EVENTS : config.Events;
    CapturedDomains domains{};
    DomainSelection selection = 0;
    if (events > memory_internal::MAX_ACTIVITY_EVENTS || TryCopyDomains(config.Domains, domains, selection) == false)
    {
        return MemoryCaptureStatus::InvalidInput;
    }
    if (gLedger.Recorder.Get() == nullptr || (selection & gLedger.Selection) != selection ||
        (selection & gLedger.MismatchedDomains) != 0 || gLedger.Recorder->GetTableLoss() != ActivityLoss::None)
    {
        return MemoryCaptureStatus::UnprovenBaseline;
    }
    SessionOwner candidate;
    const SessionConfig sessionConfig =
    {
        .DomainCount = config.Domains.GetSize(),
        .Selection = selection,
        .Slots = gLedger.Slots,
        .EventLimit = events,
    };
    if (TryCreateSession(domains, sessionConfig, candidate) == false ||
        TryCreateOwned(memory_internal::GetCaptureStorageDomain(), candidate->Checkpoints) != OwnershipStatus::Ok)
    {
        return MemoryCaptureStatus::StorageExhausted;
    }
    if (CaptureEndpoint(*candidate, INITIAL_NAME) == false)
    {
        return MemoryCaptureStatus::UnprovenBaseline;
    }
    const MemoryCheckpoint& initial = (*candidate->Checkpoints)[0];
    for (usize index = 0; index < candidate->DomainCount; ++index)
    {
        candidate->Domains[index].Begin = initial.Domains[index].Counters;
    }
    candidate->BeginTicks = initial.Ticks;
    candidate->LedgerEpoch = gLedger.Epoch;
    candidate->LedgerBeginTicks = gLedger.BeginTicks;
    candidate->LedgerSelection = gLedger.Selection;
    gLedger.Recorder->BeginJournal(candidate->Journal);
    gSession = Move(candidate);
    outCapture = ++gLastCapture;
    return MemoryCaptureStatus::Ok;
}

MemoryCaptureStatus TakeMemoryCheckpoint(MemoryCaptureId capture,
                                         const MemoryCheckpointDefinition& definition,
                                         MemoryCheckpointId& outCheckpoint) noexcept
{
    CaptureSession* sessionOrNull = FindCaptureOrNull(capture);
    if (sessionOrNull == nullptr)
    {
        return MemoryCaptureStatus::UnknownCapture;
    }
    if (sessionOrNull->isActive == false || sessionOrNull->LedgerEpoch == 0)
    {
        return MemoryCaptureStatus::WrongState;
    }
    if (sessionOrNull->CheckpointCount == MAX_MEMORY_CHECKPOINTS - 1)
    {
        return MemoryCaptureStatus::StorageExhausted;
    }
    CheckpointName name;
    if (TryCopyText(definition.Name, name) == false || HasValidExpectation(definition) == false)
    {
        return MemoryCaptureStatus::InvalidInput;
    }
    const bool isExact = CaptureLedgerCheckpoint(*sessionOrNull, name, definition.Owner, definition.Expectation);
    outCheckpoint = static_cast<MemoryCheckpointId>(sessionOrNull->CheckpointCount);
    return isExact == true ? MemoryCaptureStatus::Ok : MemoryCaptureStatus::Incomplete;
}

MemoryCaptureStatus EndMemoryCapture(MemoryCaptureId capture) noexcept
{
    CaptureSession* sessionOrNull = FindCaptureOrNull(capture);
    if (sessionOrNull == nullptr)
    {
        return MemoryCaptureStatus::UnknownCapture;
    }
    if (sessionOrNull->isActive == false)
    {
        return MemoryCaptureStatus::WrongState;
    }
    bool isIncomplete = false;
    if (sessionOrNull->LedgerEpoch != 0)
    {
        isIncomplete = CaptureEndpoint(*sessionOrNull, TERMINAL_NAME) == false;
        const MemoryCheckpoint& terminal = (*sessionOrNull->Checkpoints)[sessionOrNull->CheckpointCount - 1];
        for (usize index = 0; index < sessionOrNull->DomainCount; ++index)
        {
            sessionOrNull->Domains[index].End = terminal.Domains[index].Counters;
        }
        sessionOrNull->EndTicks = terminal.Ticks;
        gLedger.Recorder->EndJournal();
    }
    else
    {
        sessionOrNull->ActivityRecorder->EndJournal();
        DetachDomains(sessionOrNull->Domains, sessionOrNull->DomainCount);
        for (usize index = 0; index < sessionOrNull->DomainCount; ++index)
        {
            CapturedDomain& entry = sessionOrNull->Domains[index];
            entry.End = GetAllocationStatistics(*entry.Definition.DomainOrNull);
            isIncomplete = isIncomplete == true || entry.End.Validity != AccountingValidity::Valid;
        }
        sessionOrNull->EndTicks = NowTicks();
        sessionOrNull->ActivityRecorder.Reset();
    }
    isIncomplete = isIncomplete == true || sessionOrNull->Journal.Loss != ActivityLoss::None;
    sessionOrNull->isActive = false;
    return isIncomplete == true ? MemoryCaptureStatus::Incomplete : MemoryCaptureStatus::Ok;
}

MemoryCaptureStatus
ExportMemoryCapture(MemoryCaptureId capture, MemoryArtifactWriter writer, void* contextOrNull) noexcept
{
    const CaptureSession* sessionOrNull = FindCaptureOrNull(capture);
    if (sessionOrNull == nullptr)
    {
        return MemoryCaptureStatus::UnknownCapture;
    }
    if (sessionOrNull->isActive == true)
    {
        return MemoryCaptureStatus::WrongState;
    }
    if (writer == nullptr)
    {
        return MemoryCaptureStatus::InvalidInput;
    }
    BorrowedView<const MemoryCheckpoint> checkpoints;
    usize toolingBytes = sizeof(CaptureSession) + sizeof(Observation) + sizeof(gSites);
    if (sessionOrNull->LedgerEpoch != 0)
    {
        checkpoints = {sessionOrNull->Checkpoints->GetData(), sessionOrNull->CheckpointCount};
        toolingBytes += sizeof(CheckpointStorage);
    }
    const internal::SealedMemoryCapture artifact =
    {
        .Capture = capture,
        .BeginTicks = sessionOrNull->BeginTicks,
        .EndTicks = sessionOrNull->EndTicks,
        .Slots = sessionOrNull->Slots,
        .ToolingBytes = toolingBytes,
        .Domains = {sessionOrNull->Domains.GetData(), sessionOrNull->DomainCount},
        .Sites = {gSites.GetData(), sessionOrNull->SiteCount},
        .Journal = sessionOrNull->Journal,
        .LedgerEpoch = sessionOrNull->LedgerEpoch,
        .LedgerBeginTicks = sessionOrNull->LedgerBeginTicks,
        .LedgerSelection = sessionOrNull->LedgerSelection,
        .Checkpoints = checkpoints,
    };
    return internal::WriteMemoryArtifact(artifact, writer, contextOrNull) == true ? MemoryCaptureStatus::Ok
                                                                                  : MemoryCaptureStatus::WriteFailed;
}

MemoryCaptureStatus ReleaseMemoryCapture(MemoryCaptureId capture) noexcept
{
    const CaptureSession* sessionOrNull = FindCaptureOrNull(capture);
    if (sessionOrNull == nullptr)
    {
        return MemoryCaptureStatus::UnknownCapture;
    }
    if (sessionOrNull->isActive == true)
    {
        return MemoryCaptureStatus::WrongState;
    }
    gSession.Reset();
    return MemoryCaptureStatus::Ok;
}
} // namespace ludus::foundation::profiling
