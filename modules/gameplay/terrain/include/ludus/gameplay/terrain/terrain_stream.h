#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/hash/hash.hpp>
#include <ludus/physics/collision/triangle_mesh.h>

namespace ludus::gameplay::terrain
{
/// Outcome on the owning thread. Failures never replace committed coverage.
enum class TerrainStreamStatus : foundation::uint8
{
    Success,          ///< Accepted, or all pages prepared.
    Pending,          ///< Read the requested range before committing.
    InvalidArgument,  ///< Invalid configuration, demand or output pin.
    BudgetExceeded,   ///< Increase page capacity or release old pins before retrying.
    Stale,            ///< Superseded request, older revision or conflicting manifest.
    Malformed,        ///< Manifest or range failed content validation.
    AllocationFailed, ///< Could not reserve CPU storage.
    CollisionFailed,  ///< Physics rejected the exported triangles.
    NotResident,      ///< Requested collision is outside committed coverage.
};

/// One immutable page-pack range, valid only for the stream and generation that issued it.
struct TerrainPageRequest final
{
    foundation::uint64 Generation = 0; ///< Changes on each accepted demand, including retries.
    foundation::usize Index = 0;       ///< Row-major manifest index.
    foundation::uint64 Offset = 0;     ///< First byte in that revision's page pack.
    foundation::uint32 Bytes = 0;      ///< Exact read length including header and halo.
    /// Compare the generation, page index and exact byte range.
    friend constexpr bool operator==(TerrainPageRequest, TerrainPageRequest) noexcept = default;
};

/// Cumulative work since the last accepted demand. Times exclude caller-owned range I/O.
struct TerrainStreamTrace final
{
    foundation::usize Reads = 0;                 ///< Successfully decoded ranges.
    foundation::uint64 Bytes = 0;                ///< Total of those ranges in bytes.
    foundation::usize Hits = 0;                  ///< Unique demands already cached.
    foundation::usize Evictions = 0;             ///< Unreferenced pages displaced to admit the demand.
    foundation::usize Retired = 0;               ///< Previously active pages dropped at the tick boundary.
    foundation::uint64 DecodeNanoseconds = 0;    ///< Validation and decoding of complete page ranges.
    foundation::uint64 CollisionNanoseconds = 0; ///< Mesh export and PhysicsCollision cook.
};

/// Ordered visual cut and independent physical region, both in row-major manifest indices.
/// Each list contains unique indices. A page in both is loaded once. Supply all required coverage,
/// including the destination before moving an actor. Cooked pages already include their sample halo.
struct TerrainDemand final
{
    foundation::BorrowedView<const foundation::usize> Visual;   ///< All visible finest pages.
    foundation::BorrowedView<const foundation::usize> Physical; ///< Actor and swept coverage.
};

class TerrainCoverage;

/// Bounded, single-owner page stream for one World terrain. Construct a new stream per World session.
/// Process one range at a time outside simulation. Serialize publication and pin management between ticks.
/// The owner must outlive all pins. Retired unpinned slots form a least-recently-used cache.
class TerrainStream final
{
public:
    /// Empty stream. Call TryInitialize once before accepting demand.
    TerrainStream() noexcept = default;
    /// All retained coverage must have been released.
    ~TerrainStream() noexcept;
    /// The stream owns stable addresses and cannot be copied.
    TerrainStream(const TerrainStream&) = delete;
    /// Assignment would invalidate outstanding pins.
    TerrainStream& operator=(const TerrainStream&) = delete;

    /// Reserve stable slots for active, replacement, cached and retired pages combined. The axis limit
    /// bounds decoded samples, triangles per slot and the scratch required for a single page cook.
    [[nodiscard]] TerrainStreamStatus TryInitialize(foundation::usize slots, foundation::uint32 maximumCells) noexcept;

    /// Validate and reserve the union atomically. On success supersede prior preparation and return
    /// the ticket required for publication. Inputs are borrowed only for the call.
    [[nodiscard]] TerrainStreamStatus TryBegin(foundation::BorrowedView<const foundation::uint8> manifestBytes,
                                               TerrainDemand demand,
                                               foundation::uint64& outGeneration) noexcept;
    /// Borrow the validated candidate layout until cancel, commit or another accepted demand.
    /// Null when there is no outstanding request.
    [[nodiscard]] LUDUS_INLINE const content::terrain::TerrainRevisionLayout* GetPendingLayoutOrNull() const noexcept
    {
        return mPending.IsEmpty() == true ? nullptr : &mPending.GetLayout();
    }
    /// Pending writes the next exact read. Success means all requested data is prepared.
    [[nodiscard]] TerrainStreamStatus GetNext(TerrainPageRequest& outRequest) const noexcept;
    /// Consume one outstanding range. A failed read can be retried or cancelled. Bytes are never retained.
    [[nodiscard]] TerrainStreamStatus TrySupply(TerrainPageRequest request,
                                                foundation::BorrowedView<const foundation::uint8> bytes) noexcept;
    /// Ready visual pages in demand order, empty during preparation. Borrow until commit, cancel or next begin.
    [[nodiscard]] foundation::BorrowedView<const content::terrain::TerrainPage* const>
    GetPreparedVisual() const noexcept;
    /// Last published cut for device reconstruction. Borrow until the next successful commit.
    [[nodiscard]] foundation::BorrowedView<const content::terrain::TerrainPage* const> GetActiveVisual() const noexcept;
    /// Call between steps after the matching visual upload is ready, or immediately for headless use.
    /// No allocation, loading or collision cooking occurs during installation.
    [[nodiscard]] TerrainStreamStatus TryCommit(foundation::uint64 generation) noexcept;
    /// Invalidate pending work on cancellation or device loss. Active pages, pins and shapes survive.
    void Cancel() noexcept;
    /// Retain every requested committed physical page or none. Output must be empty.
    [[nodiscard]] TerrainStreamStatus TryPin(foundation::BorrowedView<const foundation::usize> indices,
                                             TerrainCoverage& outCoverage) noexcept;
    /// Monotonic committed revision, zero before first installation.
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetRevision() const noexcept
    {
        return mRevision;
    }
    /// Read counters before beginning another demand.
    [[nodiscard]] LUDUS_INLINE TerrainStreamTrace GetTrace() const noexcept
    {
        return mTrace;
    }

private:
    friend class TerrainCoverage;
    /// Stable storage for a decoded page and its optional collision shape.
    struct Slot final
    {
        content::terrain::TerrainPage Page;    ///< Canonical samples and halo, empty until supplied.
        physics::collision::TriangleMesh Mesh; ///< Local shape cooked on first physical demand.
        foundation::Fingerprint128 Manifest{}; ///< Identity of the full manifest that owns this range.
        foundation::usize Index = 0;           ///< Row-major page index within the manifest.
        foundation::usize Pins = 0;            ///< Outstanding collision leases preventing eviction.
        foundation::uint64 LastUse = 0;        ///< Last committed generation that selected the slot.
        bool IsActive = false;                 ///< Included in the current committed union.
        bool IsPhysical = false;               ///< Required for collision coverage.
    };
    /// One entry in the union of visual and physical demand.
    struct Selection final
    {
        foundation::usize Index = 0;   ///< Row-major page index within the manifest.
        Slot* StorageOrNull = nullptr; ///< Assigned on a cache hit or after victim selection.
        bool IsPhysical = false;       ///< Required for collision coverage.
    };
    using Visual = foundation::Array<const content::terrain::TerrainPage*>;
    foundation::Array<Slot> mSlots;
    foundation::Array<Selection> mPlan;
    Visual mPrepared;
    Visual mActive;
    content::terrain::TerrainManifest mPending;
    foundation::Fingerprint128 mIdentity{};
    foundation::Fingerprint128 mCommitted{};
    foundation::uint64 mGeneration = 0;
    foundation::uint64 mRevision = 0;
    foundation::uint32 mMaximumCells = 0;
    TerrainStreamTrace mTrace;

    [[nodiscard]] static TerrainStreamStatus prepareCollision(Slot& inoutSlot, TerrainStreamTrace& inoutTrace) noexcept;
};

/// Noncopyable lease on immutable collision pages. Mesh coordinates are metres from the page's
/// minimum XZ sample, with absolute codec elevations. Queries need no allocation or I/O.
class TerrainCoverage final
{
public:
    /// Empty until a successful TerrainStream::TryPin.
    TerrainCoverage() noexcept = default;
    /// Release every page on the stream owner thread.
    ~TerrainCoverage() noexcept;
    /// Acquire an independent pin through TerrainStream::TryPin instead of copying.
    TerrainCoverage(const TerrainCoverage&) = delete;
    /// Release the current pin before acquiring another.
    TerrainCoverage& operator=(const TerrainCoverage&) = delete;
    /// Drop this lease after all readers finish. Previously returned pointers expire.
    void Release() noexcept;
    /// Committed revision at acquisition, zero when empty.
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetRevision() const noexcept
    {
        return mRevision;
    }
    /// Exact canonical page for sampling and locating the mesh, null outside this lease.
    [[nodiscard]] const content::terrain::TerrainPage* GetPageOrNull(foundation::usize index) const noexcept;
    /// PhysicsCollision shape for ray and swept queries, null outside this lease.
    [[nodiscard]] const physics::collision::TriangleMesh* GetMeshOrNull(foundation::usize index) const noexcept;

private:
    friend class TerrainStream;
    foundation::Array<TerrainStream::Slot*> mSlots;
    foundation::uint64 mRevision = 0;
};
} // namespace ludus::gameplay::terrain
