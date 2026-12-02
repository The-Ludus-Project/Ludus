#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/memory/allocation_statistics.hpp>
#include <ludus/foundation/profiling/clock.hpp>
#include <ludus/foundation/profiling/memory_capture.hpp>

#include <cstdio>

namespace
{
using namespace ludus::foundation;
using namespace ludus::foundation::profiling;

constexpr usize BLOCK_BYTES = 64;
constexpr usize ALIGNMENT = 16;
constexpr usize POOL_SLOTS = 4;
constexpr AllocationOwner GALLERY{7, 1};
constexpr AllocationOwner NEXT_GALLERY{7, 2};
constexpr uint32 LOAD_LINE = 93;

struct alignas(ALIGNMENT) PoolSlot
{
    StaticArray<uint8, BLOCK_BYTES> Bytes;
    bool isUsed = false;
};

struct RecordedAllocation
{
    void* PointerOrNull = nullptr;
    uint64 EarliestTicks = 0;
    uint64 LatestTicks = 0;
};

StaticArray<PoolSlot, POOL_SLOTS> gPool{};
bool shouldReenter = false;

void* AllocateAuxiliary(void*, usize bytes, usize alignment) noexcept
{
    return GetSystemAllocationDomain().TryAllocate(bytes, alignment);
}

void FreeAuxiliary(void*, void* pointer, usize bytes, usize alignment) noexcept
{
    GetSystemAllocationDomain().Free(pointer, bytes, alignment);
}

constinit AllocationDomain gAuxiliary{nullptr, AllocateAuxiliary, FreeAuxiliary};

void* Allocate(void*, usize bytes, usize alignment) noexcept
{
    if (shouldReenter == true)
    {
        void* nestedOrNull = gAuxiliary.TryAllocate(bytes, alignment);
        gAuxiliary.Free(nestedOrNull, bytes, alignment);
    }
    if (bytes == BLOCK_BYTES && alignment == ALIGNMENT)
    {
        for (PoolSlot& slot : gPool)
        {
            if (slot.isUsed == false)
            {
                slot.isUsed = true;
                return slot.Bytes.GetData();
            }
        }
    }
    return nullptr;
}

void Free(void*, void* pointer, usize, usize) noexcept
{
    for (PoolSlot& slot : gPool)
    {
        if (slot.Bytes.GetData() == pointer)
        {
            slot.isUsed = false;
            return;
        }
    }
}

constinit AllocationDomain gDomain{nullptr, Allocate, Free};

template <usize Size>
constexpr BorrowedView<const char> GetText(const char (&text)[Size]) noexcept
{
    return {text, Size - 1};
}

bool WriteFileChunk(void* contextOrNull, BorrowedView<const char> bytes) noexcept
{
    std::FILE* file = static_cast<std::FILE*>(contextOrNull);
    return std::fwrite(bytes.GetDataOrNull(), 1, bytes.GetSize(), file) == bytes.GetSize();
}

bool ExportToFile(MemoryCaptureId capture, const char* path) noexcept
{
    std::FILE* fileOrNull = std::fopen(path, "wb");
    if (fileOrNull == nullptr)
    {
        return false;
    }
    const MemoryCaptureStatus status = ExportMemoryCapture(capture, WriteFileChunk, fileOrNull);
    const int closeStatus = std::fclose(fileOrNull);
    return status == MemoryCaptureStatus::Ok && closeStatus == 0;
}

RecordedAllocation AllocateForOwner(AllocationSiteId site, AllocationOwner owner) noexcept
{
    const uint64 earliestTicks = NowTicks();
    void* pointerOrNull = gDomain.TryAllocateAtSiteForOwner(BLOCK_BYTES, ALIGNMENT, site, owner);
    return {pointerOrNull, earliestTicks, NowTicks()};
}

bool WriteLedger(const char* path,
                 const RecordedAllocation& process,
                 const RecordedAllocation& retained,
                 uint64 unloadEarliestTicks,
                 uint64 unloadLatestTicks) noexcept
{
    std::FILE* fileOrNull = std::fopen(path, "wb");
    if (fileOrNull == nullptr)
    {
        return false;
    }
    const bool isWritten =
        std::fprintf(fileOrNull,
                     "%llu %llu %llu %llu %llu %llu %llu %llu\n",
                     static_cast<unsigned long long>(reinterpret_cast<uintptr>(process.PointerOrNull)),
                     static_cast<unsigned long long>(process.EarliestTicks),
                     static_cast<unsigned long long>(process.LatestTicks),
                     static_cast<unsigned long long>(reinterpret_cast<uintptr>(retained.PointerOrNull)),
                     static_cast<unsigned long long>(retained.EarliestTicks),
                     static_cast<unsigned long long>(retained.LatestTicks),
                     static_cast<unsigned long long>(unloadEarliestTicks),
                     static_cast<unsigned long long>(unloadLatestTicks)) > 0;
    return std::fclose(fileOrNull) == 0 && isWritten == true;
}

bool RunMixedLifetimes(const MemoryCompleteCaptureConfig& config,
                       AllocationSiteId site,
                       const char* artifact,
                       const char* ledger,
                       RecordedAllocation& outProcess,
                       RecordedAllocation& outRetained) noexcept
{
    const RecordedAllocation process = AllocateForOwner(site, PROCESS_LIFETIME_ALLOCATION_OWNER);
    MemoryCaptureId capture = 0;
    if (process.PointerOrNull == nullptr || BeginCompleteMemoryCapture(config, capture) != MemoryCaptureStatus::Ok ||
        StopMemoryLedger() != MemoryCaptureStatus::Busy ||
        ReleaseMemoryCapture(capture) != MemoryCaptureStatus::WrongState)
    {
        return false;
    }
    const RecordedAllocation first = AllocateForOwner(site, GALLERY);
    void* auxiliaryOrNull = gAuxiliary.TryAllocate(BLOCK_BYTES, ALIGNMENT);
    const RecordedAllocation second = AllocateForOwner(site, GALLERY);
    gDomain.Free(first.PointerOrNull, BLOCK_BYTES, ALIGNMENT);
    const RecordedAllocation retained = AllocateForOwner(site, GALLERY);
    gAuxiliary.Free(auxiliaryOrNull, BLOCK_BYTES, ALIGNMENT);
    if (first.PointerOrNull == nullptr || second.PointerOrNull == nullptr || auxiliaryOrNull == nullptr ||
        retained.PointerOrNull != first.PointerOrNull)
    {
        return false;
    }
    const MemoryCheckpointDefinition loaded{GetText("Gallery loaded"), GALLERY};
    MemoryCheckpointId checkpoint = 0;
    if (TakeMemoryCheckpoint(capture, loaded, checkpoint) != MemoryCaptureStatus::Ok || checkpoint != 2)
    {
        return false;
    }
    gDomain.Free(second.PointerOrNull, BLOCK_BYTES, ALIGNMENT);
    const MemoryCheckpointDefinition unloaded =
    {
        .Name = GetText("Gallery unloaded"),
        .Owner = GALLERY,
        .Expectation = MemoryCheckpointExpectation::OwnerReleased,
    };
    const uint64 unloadEarliestTicks = NowTicks();
    const MemoryCaptureStatus unloadStatus = TakeMemoryCheckpoint(capture, unloaded, checkpoint);
    const uint64 unloadLatestTicks = NowTicks();
    if (unloadStatus != MemoryCaptureStatus::Ok || checkpoint != 3)
    {
        return false;
    }
    const RecordedAllocation next = AllocateForOwner(site, NEXT_GALLERY);
    gDomain.Free(next.PointerOrNull, BLOCK_BYTES, ALIGNMENT);
    if (next.PointerOrNull == nullptr || EndMemoryCapture(capture) != MemoryCaptureStatus::Ok)
    {
        return false;
    }
    // The sealed artifact must not borrow a mutable ledger, even for covered domains.
    void* afterSealOrNull = gDomain.TryAllocate(BLOCK_BYTES, ALIGNMENT);
    gDomain.Free(afterSealOrNull, BLOCK_BYTES, ALIGNMENT);
    outProcess = process;
    outRetained = retained;
    return afterSealOrNull != nullptr && ExportToFile(capture, artifact) == true &&
           ReleaseMemoryCapture(capture) == MemoryCaptureStatus::Ok &&
           WriteLedger(ledger, process, retained, unloadEarliestTicks, unloadLatestTicks) == true;
}

bool RunJournalLoss(const MemoryCompleteCaptureConfig& config,
                    AllocationSiteId site,
                    const char* artifact,
                    RecordedAllocation& inoutRetained) noexcept
{
    MemoryCaptureId capture = 0;
    if (BeginCompleteMemoryCapture(config, capture) != MemoryCaptureStatus::Ok)
    {
        return false;
    }
    gDomain.Free(inoutRetained.PointerOrNull, BLOCK_BYTES, ALIGNMENT);
    void* auxiliaryOrNull = gAuxiliary.TryAllocate(BLOCK_BYTES, ALIGNMENT);
    const RecordedAllocation replacement = AllocateForOwner(site, NEXT_GALLERY);
    gAuxiliary.Free(auxiliaryOrNull, BLOCK_BYTES, ALIGNMENT);
    if (replacement.PointerOrNull != inoutRetained.PointerOrNull || auxiliaryOrNull == nullptr)
    {
        return false;
    }
    const MemoryCheckpointDefinition boundary =
    {
        .Name = GetText("Later gallery unloaded"),
        .Owner = GALLERY,
        .Expectation = MemoryCheckpointExpectation::OwnerReleased,
    };
    MemoryCheckpointId checkpoint = 0;
    inoutRetained = replacement;
    return TakeMemoryCheckpoint(capture, boundary, checkpoint) == MemoryCaptureStatus::Ok && checkpoint == 2 &&
           EndMemoryCapture(capture) == MemoryCaptureStatus::Incomplete && ExportToFile(capture, artifact) == true &&
           ReleaseMemoryCapture(capture) == MemoryCaptureStatus::Ok;
}

bool RunRestart(const MemoryCompleteCaptureConfig& config,
                const RecordedAllocation& process,
                const RecordedAllocation& retained,
                const char* artifact) noexcept
{
    MemoryCaptureId capture = 0;
    if (BeginCompleteMemoryCapture(config, capture) != MemoryCaptureStatus::Ok)
    {
        return false;
    }
    const MemoryCheckpointDefinition invalid{GetText("Invalid"), {}, MemoryCheckpointExpectation::OwnerReleased};
    const MemoryCheckpointDefinition boundary{GetText("Repeated observation"), GALLERY};
    MemoryCheckpointId checkpoint = 1;
    if (TakeMemoryCheckpoint(capture, invalid, checkpoint) != MemoryCaptureStatus::InvalidInput || checkpoint != 1)
    {
        return false;
    }
    for (usize index = 1; index < MAX_MEMORY_CHECKPOINTS - 1; ++index)
    {
        if (TakeMemoryCheckpoint(capture, boundary, checkpoint) != MemoryCaptureStatus::Ok || checkpoint != index + 1)
        {
            return false;
        }
    }
    if (TakeMemoryCheckpoint(capture, boundary, checkpoint) != MemoryCaptureStatus::StorageExhausted ||
        checkpoint != MAX_MEMORY_CHECKPOINTS - 1)
    {
        return false;
    }
    gDomain.Free(process.PointerOrNull, BLOCK_BYTES, ALIGNMENT);
    gDomain.Free(retained.PointerOrNull, BLOCK_BYTES, ALIGNMENT);
    return EndMemoryCapture(capture) == MemoryCaptureStatus::Ok && StopMemoryLedger() == MemoryCaptureStatus::Ok &&
           ExportToFile(capture, artifact) == true && ReleaseMemoryCapture(capture) == MemoryCaptureStatus::Ok;
}

bool RunTableLoss(AllocationDomainId domain, AllocationSiteId site, const char* artifact) noexcept
{
    const MemoryLedgerConfig ledger{ .Domains = {&domain, 1}, .LiveSlots = 2 };
    const MemoryCompleteCaptureConfig config{ .Domains = {&domain, 1} };
    if (StartMemoryLedger(ledger) != MemoryCaptureStatus::Ok)
    {
        return false;
    }
    const RecordedAllocation first = AllocateForOwner(site, GALLERY);
    MemoryCaptureId capture = 0;
    if (first.PointerOrNull == nullptr || BeginCompleteMemoryCapture(config, capture) != MemoryCaptureStatus::Ok)
    {
        return false;
    }
    const RecordedAllocation second = AllocateForOwner(site, GALLERY);
    gDomain.Free(first.PointerOrNull, BLOCK_BYTES, ALIGNMENT);
    gDomain.Free(second.PointerOrNull, BLOCK_BYTES, ALIGNMENT);
    const MemoryCheckpointDefinition boundary{GetText("Lost table"), GALLERY};
    MemoryCheckpointId checkpoint = 0;
    if (second.PointerOrNull == nullptr ||
        TakeMemoryCheckpoint(capture, boundary, checkpoint) != MemoryCaptureStatus::Incomplete || checkpoint != 2 ||
        EndMemoryCapture(capture) != MemoryCaptureStatus::Incomplete || ExportToFile(capture, artifact) == false ||
        ReleaseMemoryCapture(capture) != MemoryCaptureStatus::Ok)
    {
        return false;
    }
    MemoryCaptureId unchanged = capture;
    return BeginCompleteMemoryCapture(config, unchanged) == MemoryCaptureStatus::UnprovenBaseline &&
           unchanged == capture && StopMemoryLedger() == MemoryCaptureStatus::Ok;
}

bool RunReentry(const MemoryLedgerConfig& ledger,
                const MemoryCompleteCaptureConfig& config,
                const char* artifact) noexcept
{
    MemoryCaptureId capture = 0;
    if (StartMemoryLedger(ledger) != MemoryCaptureStatus::Ok ||
        BeginCompleteMemoryCapture(config, capture) != MemoryCaptureStatus::Ok)
    {
        return false;
    }
    shouldReenter = true;
    void* pointerOrNull = gDomain.TryAllocate(BLOCK_BYTES, ALIGNMENT);
    shouldReenter = false;
    gDomain.Free(pointerOrNull, BLOCK_BYTES, ALIGNMENT);
    return pointerOrNull != nullptr && EndMemoryCapture(capture) == MemoryCaptureStatus::Incomplete &&
           StopMemoryLedger() == MemoryCaptureStatus::Ok && ExportToFile(capture, artifact) == true &&
           ReleaseMemoryCapture(capture) == MemoryCaptureStatus::Ok;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    constexpr int ARGUMENT_COUNT = 7;
    if (argumentCount != ARGUMENT_COUNT)
    {
        return 1;
    }

    AllocationDomainId domain = 0;
    AllocationDomainId auxiliary = 0;
    AllocationSiteId site = 0;
    const MemorySiteDefinition definition =
    {
        .SourcePath = GetText("tests/sdk_consumer/memory_activity/checkpoints.cpp"),
        .Function = GetText("AllocateForOwner"),
        .Module = GetText("installed-sdk-memory-checkpoints"),
        .Line = LOAD_LINE,
    };
    if (TryRegisterAllocationDomain(gDomain, "Acceptance.Gallery", domain) != AllocationDomainRegistrationStatus::Ok ||
        TryRegisterAllocationDomain(gAuxiliary, "Acceptance.Auxiliary", auxiliary) !=
            AllocationDomainRegistrationStatus::Ok ||
        RegisterMemorySite(definition, site) != MemoryCaptureStatus::Ok)
    {
        return 1;
    }
    constexpr usize LEDGER_DOMAIN_COUNT = 2;
    const StaticArray<AllocationDomainId, LEDGER_DOMAIN_COUNT> domains{domain, auxiliary};
    const MemoryLedgerConfig ledger{ .Domains = {domains.GetData(), domains.GetSize()} };
    const MemoryCompleteCaptureConfig config{ .Domains = {&domain, 1} };
    const MemoryCompleteCaptureConfig smallJournal{ .Domains = {&domain, 1}, .Events = 1 };
    void* oldOrNull = gDomain.TryAllocate(BLOCK_BYTES, ALIGNMENT);
    const MemoryCaptureStatus unproven = StartMemoryLedger(ledger);
    gDomain.Free(oldOrNull, BLOCK_BYTES, ALIGNMENT);
    if (oldOrNull == nullptr || unproven != MemoryCaptureStatus::UnprovenBaseline ||
        StartMemoryLedger(ledger) != MemoryCaptureStatus::Ok)
    {
        return 1;
    }
    RecordedAllocation process;
    RecordedAllocation retained;
    constexpr int FULL = 1;
    constexpr int JOURNAL = 2;
    constexpr int RESTART = 3;
    constexpr int TABLE = 4;
    constexpr int REENTRY = 5;
    constexpr int FIXTURE_LEDGER = 6;
    return RunMixedLifetimes(config, site, arguments[FULL], arguments[FIXTURE_LEDGER], process, retained) == true &&
                   RunJournalLoss(smallJournal, site, arguments[JOURNAL], retained) == true &&
                   RunRestart(config, process, retained, arguments[RESTART]) == true &&
                   RunTableLoss(domain, site, arguments[TABLE]) == true &&
                   RunReentry(ledger, config, arguments[REENTRY]) == true
               ? 0
               : 1;
}
