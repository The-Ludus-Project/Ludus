#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/base/types.h>

#include <ludus/content/foliage_pages/foliage_pages.h>
#include <ludus/content/world_cells/world_cells.h>
#include <ludus/gameplay/terrain/terrain_stream.h>
#include <ludus/gameplay/world/entity_id.h>
#include <ludus/runtime/resources/manager.h>

namespace ludus::gameplay::world
{
/// Outcome of a single-owner traversal operation. Only Success publishes an output.
enum class TraversalStatus : foundation::uint8
{
    Success,    ///< Request accepted or publication complete.
    Pending,    ///< Supply missing ranges or service the resource manager and poll again.
    Invalid,    ///< Invalid footprint, session, output or page.
    Stale,      ///< Superseded ticket, duplicate completion or inactive object.
    Budget,     ///< A limit or manager table is full. Service the manager, release readers or reduce demand.
    Allocation, ///< Storage unavailable. The current generation remains usable.
    Resource,   ///< A required resource did not resolve or load. Check its binding and adapter, then begin again.
    Terrain,    ///< Repair the terrain range or collision cook.
    Foliage,    ///< Recook the tile against the requested terrain revision.
};

/// Hard per-generation limits plus a shared payload ceiling across all generations.
struct TraversalBudget final
{
    foundation::usize Pages = 0;     ///< Unique terrain and paired foliage pages per request.
    foundation::usize Objects = 0;   ///< Maximum activation and presentation rows per commit.
    foundation::usize Resources = 0; ///< Distinct required requests, excluding optional refinements.
    foundation::uint64 Bytes = 0;    ///< Encoded terrain, foliage and declared asset costs. Excludes decoded storage.
    foundation::uint32 CellsPerPage = 0; ///< Bounds decoded samples and collision work per range.
};

/// Preserve both fields when dispatching async LUFOL work. The ordinal alone is reusable.
struct TraversalFoliageRequest final
{
    foundation::uint64 Generation = 0; ///< Ticket from TryBegin.
    foundation::usize Ordinal = 0;     ///< Index into the pending GetPages view.
};

/// Application mapping in LUWCM dependency order. The provider must own this exact immutable version.
struct TraversalBinding final
{
    content::Digest Key{};                    ///< Expected cooked key, checked before requesting a required dependency.
    content::Kind Type = content::Kind::Mesh; ///< Catalog kind of this ID.
};

/// One immutable World session. Borrow all backing bytes, bindings, manager and scope until traversal destruction.
struct TraversalSource final
{
    content::world_cells::WorldCellManifestView Cells;         ///< Validated LUWCM, including global objects.
    foundation::BorrowedView<const foundation::uint8> Terrain; ///< Manifest for the signed page grid.
    foundation::uint64 Domain = 0;                             ///< Nonzero LUFOL domain for this World.
    resources::Manager* ManagerOrNull = nullptr;               ///< Required only when acquiring a resource.
    resources::ScopeHandle Scope{};                            ///< Application-owned scope for this catalog revision.
    foundation::BorrowedView<const TraversalBinding> Bindings; ///< Optional entries may be unbound.
};

/// Unique persistent object in an accepted presentation. View-only rows have no gameplay handle.
struct TraversalObject final
{
    foundation::uint32 Object = 0;   ///< LUWCM object index, stable for this session.
    EntityId Entity{};               ///< Same handle across a seam while physically active.
    foundation::uint64 Mutation = 0; ///< Game-owned save value captured at publication.
    bool IsPhysical = false;         ///< In the player footprint or always loaded.
};

/// One immutable generation, borrowed only while the corresponding reader lives.
struct TraversalView final
{
    foundation::uint64 Generation = 0;                                            ///< Nonzero accepted request.
    foundation::BorrowedView<const TraversalObject> Objects;                      ///< Unique objects in manifest order.
    foundation::BorrowedView<const content::terrain::TerrainPage* const> Terrain; ///< Same order as Foliage.
    foundation::BorrowedView<const content::foliage_pages::FoliagePageSetView> Foliage; ///< Contact-checked tiles.
    const terrain::TerrainCoverage* CollisionOrNull = nullptr;       ///< Pinned physical pages by manifest index.
    foundation::BorrowedView<const resources::LeaseToken> Resources; ///< Borrow only, in required dependency order.
};

/// Owner-thread hold. Keep one per simulation, job, rendering or GPU reader through its actual completion.
class TraversalReader final
{
public:
    /// Initially empty. Use WorldTraversal::TryRead to attach.
    TraversalReader() noexcept = default;
    /// Release on the World owner thread.
    ~TraversalReader() noexcept;
    /// Each reader counts once.
    TraversalReader(const TraversalReader&) = delete;
    /// Holds cannot be transferred.
    TraversalReader& operator=(const TraversalReader&) = delete;
    /// Return an empty view when detached. All borrows expire at Release.
    [[nodiscard]] TraversalView GetView() const noexcept;
    /// Drop this hold. Safe when empty.
    void Release() noexcept;

private:
    friend class WorldTraversal;
    struct Cut;
    Cut* mCutOrNull = nullptr;
};

/// Logical encoded payload charges. Shared assets are conservatively charged once per cut.
struct TraversalTrace final
{
    foundation::uint64 LiveBytes = 0;     ///< Current accepted products.
    foundation::uint64 RetiringBytes = 0; ///< Replaced products awaiting readers and collection.
    foundation::uint64 PendingBytes = 0;  ///< Reserved ranges, dependencies and supplied foliage.
    foundation::uint64 Cancelled = 0;     ///< Superseded or explicitly discarded generations.
};

/// Structural Commit owner for one immutable World. All calls are serialized between ticks.
/// Finish every reader before destruction. Prepare ranges outside simulation, then poll TryCommit.
class WorldTraversal final
{
public:
    /// Empty until TryInitialize succeeds.
    WorldTraversal() noexcept;
    /// Cancel outstanding requests and release remaining generations.
    ~WorldTraversal() noexcept;
    /// Owns unique request and entity identities.
    WorldTraversal(const WorldTraversal&) = delete;
    /// The owner must remain at a stable address.
    WorldTraversal& operator=(const WorldTraversal&) = delete;
    /// Bind once. Preparation failures allow retry.
    [[nodiscard]] TraversalStatus TryInitialize(const TraversalSource& source, TraversalBudget budget) noexcept;
    /// Half-open XZ metres. Include swept contact and landing halo in player. Views never activate distant gameplay.
    /// A successful begin supersedes any pending generation. Rejection preserves both pending and active cuts.
    [[nodiscard]] TraversalStatus TryBegin(content::world_cells::WorldCellBounds player,
                                           foundation::BorrowedView<const content::world_cells::WorldCellBounds> views,
                                           foundation::uint64& outGeneration) noexcept;
    /// Pending yields the next exact terrain read. Success means collision preparation is complete.
    [[nodiscard]] TraversalStatus GetNext(terrain::TerrainPageRequest& outRequest) const noexcept;
    /// Decode and cook collision on the owner thread. Rejected ranges may be retried.
    [[nodiscard]] TraversalStatus TrySupply(terrain::TerrainPageRequest request,
                                            foundation::BorrowedView<const foundation::uint8> bytes) noexcept;
    /// Pending row-major terrain indices. Deliver one LUFOL page per index in any order before commit.
    /// This borrow expires on supersession, cancellation or publication.
    [[nodiscard]] foundation::BorrowedView<const foundation::usize> GetPages() const noexcept;
    /// Copy a completed tile. Ordinal refers to GetPages. Generation guards against late results.
    [[nodiscard]] TraversalStatus TrySupplyFoliage(TraversalFoliageRequest request,
                                                   foundation::BorrowedView<const foundation::uint8> bytes) noexcept;
    /// Poll bound resources and publish only a fully pinned cut. Service the manager separately.
    /// Stale means a newer ticket replaced this one, so drop it. Other failures keep this generation pending. After
    /// Allocation or Budget, free storage, service the manager or release readers, then poll again. If Budget repeats,
    /// cancel and begin with less demand. After Resource, Terrain or Foliage cancel and begin again. The manager needs
    /// a lease per required resource for the live and pending cuts together. A held retiring generation can apply
    /// backpressure.
    [[nodiscard]] TraversalStatus TryCommit(foundation::uint64 generation) noexcept;
    /// Discard only this pending generation.
    void Cancel(foundation::uint64 generation) noexcept;
    /// Attach an empty reader to the accepted generation. False before first commit.
    [[nodiscard]] bool TryRead(TraversalReader& outReader) noexcept;
    /// Save against a live handle. Changes appear at the next publication, even after unload and return.
    [[nodiscard]] bool TrySave(EntityId entity, foundation::uint64 value) noexcept;
    /// Reclaim a replaced cut after its last reader. Also performed at begin and commit.
    void Collect() noexcept;
    /// Observe charges without changing ownership.
    [[nodiscard]] TraversalTrace GetTrace() const noexcept;

private:
    struct State;
    foundation::core::UniquePtr<State> mState;
};
} // namespace ludus::gameplay::world
