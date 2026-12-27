#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/memory/allocation_domain.hpp>

#include <ludus/graphics/render_graph_cpu/status.hpp>
#include <ludus/graphics/render_graph_cpu/texture.hpp>

namespace ludus::graphics::render_graph_cpu
{
/// @brief Identity of one logical graph resource. It never contains or implies a host address.
struct CpuResource final
{
    foundation::uint32 Index = 0;      ///< Slot in the issuing store.
    foundation::uint32 Generation = 0; ///< Slot generation; zero is never issued.

    /// @brief Compare slot and generation.
    [[nodiscard]] friend constexpr bool operator==(const CpuResource&, const CpuResource&) noexcept = default;
};

/// @brief Version value that names no contents.
inline constexpr foundation::uint32 CPU_NO_VERSION = 0;

/// @brief One immutable generation of a logical resource's contents.
///
/// Versions of a resource count up from one. A version keeps the same identity when the host storage that held an
/// earlier version is reused for a later one, and two live versions never share storage.
struct CpuResourceVersion final
{
    CpuResource Resource = {};                   ///< Logical resource.
    foundation::uint32 Version = CPU_NO_VERSION; ///< One-based contents version.
};

/// @brief Largest accepted resource and version capacity of a store.
inline constexpr foundation::uint32 MAX_CPU_STORE_RECORDS = 65536;
/// @brief Default logical resource capacity.
inline constexpr foundation::uint32 DEFAULT_CPU_RESOURCE_CAPACITY = 256;
/// @brief Default live version capacity.
inline constexpr foundation::uint32 DEFAULT_CPU_VERSION_CAPACITY = 1024;
/// @brief Default storage budget, 1 GiB.
inline constexpr foundation::usize DEFAULT_CPU_STORAGE_BYTES = 1073741824;
/// @brief Default unused storage kept for reuse, 256 MiB.
inline constexpr foundation::usize DEFAULT_CPU_RETAINED_BYTES = 268435456;

/// @brief Fixed limits of one resource store.
struct CpuResourceStoreLimits final
{
    /// Simultaneous logical resources, 1 to MAX_CPU_STORE_RECORDS.
    foundation::uint32 MaxResources = DEFAULT_CPU_RESOURCE_CAPACITY;
    /// Simultaneous live versions, 1 to MAX_CPU_STORE_RECORDS. Every version that one plan writes counts until the
    /// plan ends.
    foundation::uint32 MaxVersions = DEFAULT_CPU_VERSION_CAPACITY;
    /// Requested bytes of live and retained storage together, without alignment and guard padding.
    foundation::usize MaxBytes = DEFAULT_CPU_STORAGE_BYTES;
    /// Bytes of unused storage kept for reuse. Zero returns every allocation as soon as its last lease ends.
    foundation::usize MaxRetainedBytes = DEFAULT_CPU_RETAINED_BYTES;
};

/// @brief Aggregate storage state for diagnostics and lifetime tests.
struct CpuResourceStoreSnapshot final
{
    foundation::usize LiveBytes = 0;         ///< Storage held by live versions and executing passes.
    foundation::usize RetainedBytes = 0;     ///< Unused storage kept for reuse.
    foundation::usize PeakLiveBytes = 0;     ///< Largest LiveBytes since initialization.
    foundation::uint32 LiveVersionCount = 0; ///< Versions with at least one lease.
    foundation::uint32 LiveBackingCount = 0; ///< Allocations held by live versions and executing passes.
    foundation::uint64 AllocationCount = 0;  ///< Allocations requested from the domain.
    foundation::uint64 ReuseCount = 0;       ///< Times retained storage served a new version.
};

/// @brief Host storage that currently holds one version, without exposing its address.
struct CpuBackingIdentity final
{
    foundation::uint32 Index = 0; ///< Backing slot.
    foundation::uint64 Use = 0;   ///< Number of times the slot was acquired; it changes on every reuse.
};

// Storage of CpuResourceStore. Not public API.
namespace detail
{
inline constexpr foundation::uint32 NO_BACKING = static_cast<foundation::uint32>(-1);

struct ResourceRecord final
{
    CpuTextureDescription Texture;          // Valid only when IsTexture.
    foundation::usize ByteExtent = 0;       // Bytes of every version.
    foundation::uint32 Generation = 0;      // Advances when the slot is reused.
    foundation::uint32 LatestVersion = 0;   // Newest published or planned version.
    foundation::uint32 PlanBaseVersion = 0; // LatestVersion when the current plan started.
    foundation::uint32 LiveVersionCount = 0;
    bool IsTexture = false;
    bool IsLive = false;
};

struct VersionRecord final
{
    foundation::uint32 Resource = 0;
    foundation::uint32 Version = CPU_NO_VERSION; // CPU_NO_VERSION marks a free record.
    foundation::uint32 CallerLeaseCount = 0;
    foundation::uint32 PlanLeaseCount = 0; // Remaining uses and exports of the executing plan.
    // NO_BACKING before the producing pass starts and after the storage moved to the next version.
    foundation::uint32 Backing = NO_BACKING;
};

struct BackingRecord final
{
    foundation::uint8* DataOrNull = nullptr;
    foundation::usize Capacity = 0;
    foundation::uint64 UseCount = 0;
    bool IsInUse = false;
};
} // namespace detail

/// @brief Owner of logical resources, their live versions and the host storage behind them.
///
/// Every live version has a lease count. Callers hold leases on versions they write or export. CpuGraphExecutor holds
/// one lease for each remaining use of a version in a plan, and releases it only after every group range of that use
/// has returned. Storage is reused only after the count reaches zero.
///
/// @note Not thread-safe. One owner thread calls the store and CpuGraphExecutor::Execute; workers never touch it.
class CpuResourceStore final
{
public:
    /// @brief Construct an empty store without allocating.
    CpuResourceStore() noexcept = default;
    /// @brief Free all storage. Outstanding leases end with the store.
    ~CpuResourceStore() noexcept;
    /// @brief Stores own allocations and issue identities, so they cannot be copied.
    CpuResourceStore(const CpuResourceStore&) = delete;
    /// @brief Stores cannot be copied.
    CpuResourceStore& operator=(const CpuResourceStore&) = delete;
    /// @brief Stores cannot move while an executor refers to them.
    CpuResourceStore(CpuResourceStore&&) = delete;
    /// @brief Stores cannot move.
    CpuResourceStore& operator=(CpuResourceStore&&) = delete;

    /// @brief Allocate the fixed record tables.
    /// @param limits Capacity and byte limits.
    /// @param domain Thread-safe domain that provides resource storage. It must outlive the store.
    /// @return Success, InvalidArgument, AlreadyInitialized or OutOfMemory. A failure leaves the store uninitialized.
    [[nodiscard]] CpuGraphStatus
    Initialize(const CpuResourceStoreLimits& limits = {},
               const foundation::AllocationDomain& domain = foundation::GetSystemAllocationDomain()) noexcept;

    /// @brief Declare a logical buffer without allocating contents.
    /// @param byteExtent Nonzero size of every version, at most MaxBytes.
    /// @param outResource New identity; unchanged on failure.
    /// @return Success, NotInitialized, InvalidArgument or BudgetExceeded.
    [[nodiscard]] CpuGraphStatus CreateBuffer(foundation::usize byteExtent, CpuResource& outResource) noexcept;

    /// @brief Declare a logical texture without allocating contents.
    /// @param description Shape and format of every version.
    /// @param outResource New identity; unchanged on failure.
    /// @return Success, NotInitialized, InvalidArgument or BudgetExceeded.
    [[nodiscard]] CpuGraphStatus CreateTexture(const CpuTextureDescription& description,
                                               CpuResource& outResource) noexcept;

    /// @brief Retire a logical resource and invalidate its handle.
    /// @return Success, InvalidResource, or Busy while a version still has a lease.
    [[nodiscard]] CpuGraphStatus Destroy(CpuResource resource) noexcept;

    /// @brief Publish host contents as the next version, for example scene records, constants or a sampled image.
    /// @param resource Destination resource.
    /// @param bytes Exactly the resource's byte extent. Texture bytes use TryGetCpuTextureByteExtent's layout.
    /// @param outVersion New version with one lease owned by the caller; unchanged on failure.
    /// @return Success, NotInitialized, InvalidResource, InvalidArgument, BudgetExceeded or OutOfMemory.
    [[nodiscard]] CpuGraphStatus Write(CpuResource resource,
                                       foundation::BorrowedView<const foundation::uint8> bytes,
                                       CpuResourceVersion& outVersion) noexcept;

    /// @brief Copy one live version to caller storage.
    /// @param version Live version.
    /// @param outBytes Exactly the resource's byte extent; unchanged on failure.
    /// @return Success, NotInitialized, InvalidResource, InvalidVersion or InvalidArgument.
    [[nodiscard]] CpuGraphStatus Read(CpuResourceVersion version,
                                      foundation::BorrowedView<foundation::uint8> outBytes) const noexcept;

    /// @brief Add one lease to a live version.
    /// @return Success, NotInitialized, InvalidResource or InvalidVersion.
    [[nodiscard]] CpuGraphStatus Retain(CpuResourceVersion version) noexcept;

    /// @brief End one lease held by the caller. The last lease recycles the version's storage.
    /// @return Success, NotInitialized, InvalidResource or InvalidVersion.
    [[nodiscard]] CpuGraphStatus Release(CpuResourceVersion version) noexcept;

    /// @brief Return the newest version number of a resource, or CPU_NO_VERSION for none or an invalid handle.
    /// The next plan writes the following number.
    [[nodiscard]] foundation::uint32 GetLatestVersion(CpuResource resource) const noexcept;

    /// @brief Identify the storage that currently holds a version.
    /// @param version Live version.
    /// @param outIdentity Slot and acquisition count; unchanged on failure.
    /// @return Success, NotInitialized, InvalidResource or InvalidVersion.
    [[nodiscard]] CpuGraphStatus GetBackingIdentity(CpuResourceVersion version,
                                                    CpuBackingIdentity& outIdentity) const noexcept;

    /// @brief Return retained, unused storage to the allocation domain.
    void Trim() noexcept;

    /// @brief Read the aggregate storage counters.
    [[nodiscard]] CpuResourceStoreSnapshot GetSnapshot() const noexcept;

private:
    friend struct CpuResourceStoreAccess;

    static constexpr foundation::uint32 NO_BACKING = detail::NO_BACKING;
    using ResourceRecord = detail::ResourceRecord;
    using VersionRecord = detail::VersionRecord;
    using BackingRecord = detail::BackingRecord;

    [[nodiscard]] CpuGraphStatus addResource(const ResourceRecord& record, CpuResource& outResource) noexcept;
    [[nodiscard]] const ResourceRecord* findResourceOrNull(CpuResource resource) const noexcept;
    [[nodiscard]] CpuGraphStatus findVersion(CpuResourceVersion version, foundation::uint32& outIndex) const noexcept;
    [[nodiscard]] CpuGraphStatus acquireBacking(foundation::usize byteExtent, foundation::uint32& outBacking) noexcept;
    [[nodiscard]] CpuGraphStatus addVersion(foundation::uint32 resource, foundation::uint32& outIndex) noexcept;
    void releaseBacking(foundation::uint32 backing) noexcept;
    void freeBacking(BackingRecord& inoutBacking) noexcept;
    void removeUnleasedVersion(foundation::uint32 versionIndex) noexcept;
    void removeVersion(foundation::uint32 versionIndex) noexcept;

    foundation::Array<ResourceRecord> mResources;
    foundation::Array<VersionRecord> mVersions;
    foundation::Array<BackingRecord> mBackings;
    CpuResourceStoreLimits mLimits;
    CpuResourceStoreSnapshot mSnapshot;
    const foundation::AllocationDomain* mDomainOrNull = nullptr;
};
} // namespace ludus::graphics::render_graph_cpu
