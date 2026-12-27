#include <ludus/graphics/render_graph_cpu/resource_store.hpp>

#include <ludus/foundation/base/core.h>

#include <ludus/content/render_graph_format/cpu_artifact.h>

#include "internal/store_access.hpp"

#include <cstring>

namespace ludus::graphics::render_graph_cpu
{
using content::render_graph_format::CPU_BUFFER_GUARD_BYTES;
using content::render_graph_format::MAX_CPU_BINDINGS;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

namespace
{
// Cache-line alignment keeps unrelated versions from sharing a line and exceeds every shader type's alignment.
constexpr usize STORAGE_ALIGNMENT = 64;
// Retained storage serves a request only when it wastes less than the request itself.
constexpr usize MAX_REUSE_CAPACITY_RATIO = 2;
} // namespace

CpuResourceStore::~CpuResourceStore() noexcept
{
    for (BackingRecord& backing : mBackings)
    {
        freeBacking(backing);
    }
}

CpuGraphStatus CpuResourceStore::Initialize(const CpuResourceStoreLimits& limits,
                                            const foundation::AllocationDomain& domain) noexcept
{
    if (mDomainOrNull != nullptr)
    {
        return CpuGraphStatus::AlreadyInitialized;
    }
    if (limits.MaxResources == 0 || limits.MaxResources > MAX_CPU_STORE_RECORDS || limits.MaxVersions == 0 ||
        limits.MaxVersions > MAX_CPU_STORE_RECORDS || limits.MaxBytes == 0 ||
        limits.MaxBytes > static_cast<usize>(-1) / 2 - CPU_BUFFER_GUARD_BYTES)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    foundation::Array<ResourceRecord> resources;
    foundation::Array<VersionRecord> versions;
    foundation::Array<BackingRecord> backings;
    // One pass can hold working storage for each binding beside every live version.
    if (resources.TryResize(limits.MaxResources) == false || versions.TryResize(limits.MaxVersions) == false ||
        backings.TryResize(usize{limits.MaxVersions} + MAX_CPU_BINDINGS) == false)
    {
        return CpuGraphStatus::OutOfMemory;
    }
    mResources = static_cast<foundation::Array<ResourceRecord>&&>(resources);
    mVersions = static_cast<foundation::Array<VersionRecord>&&>(versions);
    mBackings = static_cast<foundation::Array<BackingRecord>&&>(backings);
    mLimits = limits;
    mDomainOrNull = &domain;
    return CpuGraphStatus::Success;
}

CpuGraphStatus CpuResourceStore::CreateBuffer(usize byteExtent, CpuResource& outResource) noexcept
{
    if (byteExtent == 0)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    ResourceRecord record;
    record.ByteExtent = byteExtent;
    return addResource(record, outResource);
}

CpuGraphStatus CpuResourceStore::CreateTexture(const CpuTextureDescription& description,
                                               CpuResource& outResource) noexcept
{
    ResourceRecord record;
    record.Texture = description;
    record.IsTexture = true;
    const CpuGraphStatus status = TryGetCpuTextureByteExtent(description, record.ByteExtent);
    return status == CpuGraphStatus::Success ? addResource(record, outResource) : status;
}

CpuGraphStatus CpuResourceStore::addResource(const ResourceRecord& record, CpuResource& outResource) noexcept
{
    if (mDomainOrNull == nullptr)
    {
        return CpuGraphStatus::NotInitialized;
    }
    if (record.ByteExtent > mLimits.MaxBytes)
    {
        return CpuGraphStatus::BudgetExceeded;
    }
    for (uint32 index = 0; index < mLimits.MaxResources; ++index)
    {
        ResourceRecord& slot = mResources[index];
        // A slot whose generation cannot advance is retired instead of issuing an identity twice.
        if (slot.IsLive == false && slot.Generation != static_cast<uint32>(-1))
        {
            const uint32 generation = slot.Generation + 1;
            slot = record;
            slot.Generation = generation;
            slot.IsLive = true;
            outResource = { .Index = index, .Generation = generation };
            return CpuGraphStatus::Success;
        }
    }
    return CpuGraphStatus::BudgetExceeded;
}

CpuGraphStatus CpuResourceStore::Destroy(CpuResource resource) noexcept
{
    const ResourceRecord* recordOrNull = findResourceOrNull(resource);
    if (recordOrNull == nullptr)
    {
        return CpuGraphStatus::InvalidResource;
    }
    if (recordOrNull->LiveVersionCount != 0)
    {
        return CpuGraphStatus::Busy;
    }
    mResources[resource.Index].IsLive = false;
    return CpuGraphStatus::Success;
}

const CpuResourceStore::ResourceRecord* CpuResourceStore::findResourceOrNull(CpuResource resource) const noexcept
{
    if (resource.Index >= mResources.GetSize())
    {
        return nullptr;
    }
    const ResourceRecord& record = mResources[resource.Index];
    return record.IsLive == true && record.Generation == resource.Generation ? &record : nullptr;
}

CpuGraphStatus CpuResourceStore::findVersion(CpuResourceVersion version, uint32& outIndex) const noexcept
{
    if (mDomainOrNull == nullptr)
    {
        return CpuGraphStatus::NotInitialized;
    }
    if (findResourceOrNull(version.Resource) == nullptr)
    {
        return CpuGraphStatus::InvalidResource;
    }
    if (version.Version != CPU_NO_VERSION)
    {
        for (uint32 index = 0; index < mLimits.MaxVersions; ++index)
        {
            const VersionRecord& record = mVersions[index];
            if (record.Version == version.Version && record.Resource == version.Resource.Index)
            {
                outIndex = index;
                return CpuGraphStatus::Success;
            }
        }
    }
    return CpuGraphStatus::InvalidVersion;
}

CpuGraphStatus CpuResourceStore::acquireBacking(usize byteExtent, uint32& outBacking) noexcept
{
    uint32 bestIndex = NO_BACKING;
    uint32 emptyIndex = NO_BACKING;
    for (uint32 index = 0; index < mBackings.GetSize(); ++index)
    {
        const BackingRecord& backing = mBackings[index];
        if (backing.IsInUse == true)
        {
            continue;
        }
        if (backing.DataOrNull == nullptr)
        {
            emptyIndex = emptyIndex == NO_BACKING ? index : emptyIndex;
        }
        else if (backing.Capacity >= byteExtent && backing.Capacity / MAX_REUSE_CAPACITY_RATIO <= byteExtent &&
                 (bestIndex == NO_BACKING || backing.Capacity < mBackings[bestIndex].Capacity))
        {
            bestIndex = index;
        }
    }
    if (bestIndex != NO_BACKING)
    {
        mSnapshot.RetainedBytes -= mBackings[bestIndex].Capacity;
        ++mSnapshot.ReuseCount;
    }
    else
    {
        if (byteExtent > mLimits.MaxBytes - mSnapshot.LiveBytes)
        {
            return CpuGraphStatus::BudgetExceeded;
        }
        if (emptyIndex == NO_BACKING || byteExtent > mLimits.MaxBytes - mSnapshot.LiveBytes - mSnapshot.RetainedBytes)
        {
            Trim();
            emptyIndex = NO_BACKING;
        }
        for (uint32 index = 0; index < mBackings.GetSize() && emptyIndex == NO_BACKING; ++index)
        {
            emptyIndex = mBackings[index].DataOrNull == nullptr ? index : emptyIndex;
        }
        if (emptyIndex == NO_BACKING)
        {
            return CpuGraphStatus::BudgetExceeded;
        }
        BackingRecord& backing = mBackings[emptyIndex];
        ++mSnapshot.AllocationCount;
        backing.DataOrNull =
            static_cast<uint8*>(mDomainOrNull->TryAllocate(byteExtent + CPU_BUFFER_GUARD_BYTES, STORAGE_ALIGNMENT));
        if (backing.DataOrNull == nullptr)
        {
            return CpuGraphStatus::OutOfMemory;
        }
        std::memset(backing.DataOrNull, 0, byteExtent + CPU_BUFFER_GUARD_BYTES);
        backing.Capacity = byteExtent;
        bestIndex = emptyIndex;
    }
    BackingRecord& acquired = mBackings[bestIndex];
    acquired.IsInUse = true;
    ++acquired.UseCount;
    mSnapshot.LiveBytes += acquired.Capacity;
    ++mSnapshot.LiveBackingCount;
    mSnapshot.PeakLiveBytes =
        mSnapshot.LiveBytes > mSnapshot.PeakLiveBytes ? mSnapshot.LiveBytes : mSnapshot.PeakLiveBytes;
    outBacking = bestIndex;
    return CpuGraphStatus::Success;
}

void CpuResourceStore::releaseBacking(uint32 backing) noexcept
{
    BackingRecord& record = mBackings[backing];
    LUDUS_ASSERT(record.IsInUse == true);
    record.IsInUse = false;
    mSnapshot.LiveBytes -= record.Capacity;
    --mSnapshot.LiveBackingCount;
    mSnapshot.RetainedBytes += record.Capacity;
    if (mSnapshot.RetainedBytes > mLimits.MaxRetainedBytes)
    {
        freeBacking(record);
    }
}

void CpuResourceStore::freeBacking(BackingRecord& inoutBacking) noexcept
{
    if (inoutBacking.DataOrNull == nullptr)
    {
        return;
    }
    mDomainOrNull->Free(inoutBacking.DataOrNull, inoutBacking.Capacity + CPU_BUFFER_GUARD_BYTES, STORAGE_ALIGNMENT);
    if (inoutBacking.IsInUse == false)
    {
        mSnapshot.RetainedBytes -= inoutBacking.Capacity;
    }
    inoutBacking.DataOrNull = nullptr;
    inoutBacking.Capacity = 0;
}

void CpuResourceStore::Trim() noexcept
{
    for (BackingRecord& backing : mBackings)
    {
        if (backing.IsInUse == false)
        {
            freeBacking(backing);
        }
    }
}

CpuGraphStatus CpuResourceStore::addVersion(uint32 resource, uint32& outIndex) noexcept
{
    ResourceRecord& owner = mResources[resource];
    if (owner.LatestVersion == static_cast<uint32>(-1))
    {
        return CpuGraphStatus::BudgetExceeded;
    }
    for (uint32 index = 0; index < mLimits.MaxVersions; ++index)
    {
        VersionRecord& record = mVersions[index];
        if (record.Version == CPU_NO_VERSION)
        {
            ++owner.LatestVersion;
            ++owner.LiveVersionCount;
            ++mSnapshot.LiveVersionCount;
            record.Resource = resource;
            record.Version = owner.LatestVersion;
            outIndex = index;
            return CpuGraphStatus::Success;
        }
    }
    return CpuGraphStatus::BudgetExceeded;
}

void CpuResourceStore::removeVersion(uint32 versionIndex) noexcept
{
    VersionRecord& record = mVersions[versionIndex];
    if (record.Backing != NO_BACKING)
    {
        releaseBacking(record.Backing);
    }
    --mResources[record.Resource].LiveVersionCount;
    --mSnapshot.LiveVersionCount;
    record = {};
}

void CpuResourceStore::removeUnleasedVersion(uint32 versionIndex) noexcept
{
    const VersionRecord& record = mVersions[versionIndex];
    if (record.CallerLeaseCount == 0 && record.PlanLeaseCount == 0)
    {
        removeVersion(versionIndex);
    }
}

CpuGraphStatus CpuResourceStore::Write(CpuResource resource,
                                       foundation::BorrowedView<const uint8> bytes,
                                       CpuResourceVersion& outVersion) noexcept
{
    if (mDomainOrNull == nullptr)
    {
        return CpuGraphStatus::NotInitialized;
    }
    const ResourceRecord* recordOrNull = findResourceOrNull(resource);
    if (recordOrNull == nullptr)
    {
        return CpuGraphStatus::InvalidResource;
    }
    if (bytes.IsValid() == false || bytes.GetSize() != recordOrNull->ByteExtent)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    uint32 backing = NO_BACKING;
    CpuGraphStatus status = acquireBacking(bytes.GetSize(), backing);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    std::memcpy(mBackings[backing].DataOrNull, bytes.GetDataOrNull(), bytes.GetSize());
    uint32 index = 0;
    status = addVersion(resource.Index, index);
    if (status != CpuGraphStatus::Success)
    {
        releaseBacking(backing);
        return status;
    }
    mVersions[index].Backing = backing;
    mVersions[index].CallerLeaseCount = 1;
    outVersion = { .Resource = resource, .Version = recordOrNull->LatestVersion };
    return CpuGraphStatus::Success;
}

CpuGraphStatus CpuResourceStore::Read(CpuResourceVersion version,
                                      foundation::BorrowedView<uint8> outBytes) const noexcept
{
    uint32 index = 0;
    const CpuGraphStatus status = findVersion(version, index);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    if (outBytes.IsValid() == false || outBytes.GetSize() != mResources[version.Resource.Index].ByteExtent)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    std::memcpy(outBytes.GetDataOrNull(), mBackings[mVersions[index].Backing].DataOrNull, outBytes.GetSize());
    return CpuGraphStatus::Success;
}

CpuGraphStatus CpuResourceStore::Retain(CpuResourceVersion version) noexcept
{
    uint32 index = 0;
    const CpuGraphStatus status = findVersion(version, index);
    if (status == CpuGraphStatus::Success)
    {
        VersionRecord& record = mVersions[index];
        if (record.CallerLeaseCount == static_cast<uint32>(-1))
        {
            return CpuGraphStatus::BudgetExceeded;
        }
        ++record.CallerLeaseCount;
    }
    return status;
}

CpuGraphStatus CpuResourceStore::Release(CpuResourceVersion version) noexcept
{
    uint32 index = 0;
    const CpuGraphStatus status = findVersion(version, index);
    if (status == CpuGraphStatus::Success)
    {
        --mVersions[index].CallerLeaseCount;
        removeUnleasedVersion(index);
    }
    return status;
}

uint32 CpuResourceStore::GetLatestVersion(CpuResource resource) const noexcept
{
    const ResourceRecord* recordOrNull = findResourceOrNull(resource);
    return recordOrNull == nullptr ? CPU_NO_VERSION : recordOrNull->LatestVersion;
}

CpuGraphStatus CpuResourceStore::GetBackingIdentity(CpuResourceVersion version,
                                                    CpuBackingIdentity& outIdentity) const noexcept
{
    uint32 index = 0;
    const CpuGraphStatus status = findVersion(version, index);
    if (status == CpuGraphStatus::Success)
    {
        const uint32 backing = mVersions[index].Backing;
        outIdentity = { .Index = backing, .Use = mBackings[backing].UseCount };
    }
    return status;
}

CpuResourceStoreSnapshot CpuResourceStore::GetSnapshot() const noexcept
{
    return mSnapshot;
}

bool CpuResourceStoreAccess::IsInitialized(const CpuResourceStore& store) noexcept
{
    return store.mDomainOrNull != nullptr;
}

void CpuResourceStoreAccess::BeginPlan(CpuResourceStore& inoutStore) noexcept
{
    for (CpuResourceStore::ResourceRecord& record : inoutStore.mResources)
    {
        record.PlanBaseVersion = record.LatestVersion;
    }
}

bool CpuResourceStoreAccess::FindResource(const CpuResourceStore& store,
                                          CpuResource resource,
                                          ResourceView& outView) noexcept
{
    const CpuResourceStore::ResourceRecord* recordOrNull = store.findResourceOrNull(resource);
    if (recordOrNull == nullptr)
    {
        return false;
    }
    outView =
    {
        .Texture = recordOrNull->Texture,
        .ByteExtent = recordOrNull->ByteExtent,
        .IsTexture = recordOrNull->IsTexture,
    };
    return true;
}

CpuGraphStatus CpuResourceStoreAccess::PlanRead(CpuResourceStore& inoutStore, CpuResourceVersion version) noexcept
{
    uint32 index = 0;
    const CpuGraphStatus status = inoutStore.findVersion(version, index);
    if (status == CpuGraphStatus::Success)
    {
        ++inoutStore.mVersions[index].PlanLeaseCount;
    }
    return status;
}

CpuGraphStatus CpuResourceStoreAccess::PlanWrite(CpuResourceStore& inoutStore, CpuResourceVersion version) noexcept
{
    const uint32 latest = inoutStore.mResources[version.Resource.Index].LatestVersion;
    if (version.Version == CPU_NO_VERSION || version.Version - 1 != latest)
    {
        return CpuGraphStatus::InvalidVersion;
    }
    uint32 index = 0;
    const CpuGraphStatus status = inoutStore.addVersion(version.Resource.Index, index);
    if (status == CpuGraphStatus::Success)
    {
        inoutStore.mVersions[index].PlanLeaseCount = 1;
    }
    return status;
}

CpuGraphStatus CpuResourceStoreAccess::PlanExport(CpuResourceStore& inoutStore, CpuResourceVersion version) noexcept
{
    const CpuGraphStatus status = PlanRead(inoutStore, version);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    return version.Version > inoutStore.mResources[version.Resource.Index].PlanBaseVersion
               ? CpuGraphStatus::Success
               : CpuGraphStatus::InvalidVersion;
}

uint32 CpuResourceStoreAccess::requireVersion(const CpuResourceStore& store, CpuResourceVersion version) noexcept
{
    uint32 index = 0;
    const CpuGraphStatus status = store.findVersion(version, index);
    LUDUS_REQUIRE(status == CpuGraphStatus::Success, "A validated plan lost a leased resource version");
    return index;
}

uint8* CpuResourceStoreAccess::GetData(const CpuResourceStore& store, CpuResourceVersion version) noexcept
{
    const uint32 backing = store.mVersions[requireVersion(store, version)].Backing;
    LUDUS_REQUIRE(backing != CpuResourceStore::NO_BACKING, "A planned version was used before its producer ran");
    return store.mBackings[backing].DataOrNull;
}

CpuGraphStatus
CpuResourceStoreAccess::BeginWrite(CpuResourceStore& inoutStore, CpuResourceVersion version, uint32 source) noexcept
{
    CpuResourceStore::VersionRecord& target = inoutStore.mVersions[requireVersion(inoutStore, version)];
    const usize byteExtent = inoutStore.mResources[version.Resource.Index].ByteExtent;
    if (source == CPU_NO_VERSION)
    {
        return AcquireScratch(inoutStore, byteExtent, target.Backing);
    }
    CpuResourceStore::VersionRecord& origin =
        inoutStore.mVersions[requireVersion(inoutStore, { .Resource = version.Resource, .Version = source })];
    // This use holds the only lease: no caller, export, later pass or other binding can observe the source again.
    if (origin.CallerLeaseCount == 0 && origin.PlanLeaseCount == 1)
    {
        target.Backing = origin.Backing;
        origin.Backing = CpuResourceStore::NO_BACKING;
        return CpuGraphStatus::Success;
    }
    const CpuGraphStatus status = inoutStore.acquireBacking(byteExtent, target.Backing);
    if (status == CpuGraphStatus::Success)
    {
        std::memcpy(inoutStore.mBackings[target.Backing].DataOrNull,
                    inoutStore.mBackings[origin.Backing].DataOrNull,
                    byteExtent);
    }
    return status;
}

void CpuResourceStoreAccess::EndUse(CpuResourceStore& inoutStore, CpuResourceVersion version) noexcept
{
    const uint32 index = requireVersion(inoutStore, version);
    LUDUS_ASSERT(inoutStore.mVersions[index].PlanLeaseCount > 0);
    --inoutStore.mVersions[index].PlanLeaseCount;
    inoutStore.removeUnleasedVersion(index);
}

void CpuResourceStoreAccess::PublishExport(CpuResourceStore& inoutStore, CpuResourceVersion version) noexcept
{
    CpuResourceStore::VersionRecord& record = inoutStore.mVersions[requireVersion(inoutStore, version)];
    --record.PlanLeaseCount;
    ++record.CallerLeaseCount;
}

void CpuResourceStoreAccess::RollBackPlan(CpuResourceStore& inoutStore) noexcept
{
    for (uint32 index = 0; index < inoutStore.mLimits.MaxVersions; ++index)
    {
        CpuResourceStore::VersionRecord& record = inoutStore.mVersions[index];
        if (record.Version == CPU_NO_VERSION)
        {
            continue;
        }
        record.PlanLeaseCount = 0;
        if (record.Version > inoutStore.mResources[record.Resource].PlanBaseVersion)
        {
            inoutStore.removeVersion(index);
        }
    }
    for (CpuResourceStore::ResourceRecord& record : inoutStore.mResources)
    {
        record.LatestVersion = record.PlanBaseVersion;
    }
}

CpuGraphStatus
CpuResourceStoreAccess::AcquireScratch(CpuResourceStore& inoutStore, usize byteExtent, uint32& outBacking) noexcept
{
    const CpuGraphStatus status = inoutStore.acquireBacking(byteExtent, outBacking);
    if (status == CpuGraphStatus::Success)
    {
        std::memset(inoutStore.mBackings[outBacking].DataOrNull, 0, byteExtent);
    }
    return status;
}

uint8* CpuResourceStoreAccess::GetScratch(const CpuResourceStore& store, uint32 backing) noexcept
{
    return store.mBackings[backing].DataOrNull;
}

void CpuResourceStoreAccess::ReleaseScratch(CpuResourceStore& inoutStore, uint32 backing) noexcept
{
    inoutStore.releaseBacking(backing);
}
} // namespace ludus::graphics::render_graph_cpu
