#include <ludus/gameplay/playable_world/world_traversal.h>

#include "internal/foliage_contact.h"

#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/world/entity_registry.h>

#include <new>

namespace ludus::gameplay::world
{
using namespace foundation;
namespace cells = content::world_cells;
namespace plants = content::foliage_pages;
namespace surface = content::terrain;
namespace
{
using Bounds = cells::WorldCellBounds;
using Result = TraversalStatus;
using StreamStatus = terrain::TerrainStreamStatus;
using Bytes = BorrowedView<const uint8>;

bool IsValid(const Bounds& bounds) noexcept
{
    return math::IsFinite(bounds.MinimumX) == true && math::IsFinite(bounds.MinimumZ) == true &&
           math::IsFinite(bounds.MaximumX) == true && math::IsFinite(bounds.MaximumZ) == true &&
           bounds.MinimumX < bounds.MaximumX && bounds.MinimumZ < bounds.MaximumZ;
}

bool Intersects(const Bounds& left, const Bounds& right) noexcept
{
    return left.MinimumX < right.MaximumX && right.MinimumX < left.MaximumX && left.MinimumZ < right.MaximumZ &&
           right.MinimumZ < left.MaximumZ;
}

// Full manager tables drain as the manager is serviced and readers release leases. They do not invalidate a binding.
Result BeginRequest(resources::Manager& inoutManager,
                    resources::ScopeHandle scope,
                    resources::AssetHandle asset,
                    resources::RequestHandle& outRequest) noexcept
{
    const resources::Status status = inoutManager.BeginAcquire(scope, asset, outRequest);
    if (status == resources::Status::Ok)
    {
        return Result::Success;
    }
    const bool isFull = status == resources::Status::QueueFull || status == resources::Status::BudgetExceeded;
    return isFull == true ? Result::Budget : Result::Resource;
}

// A failed load keeps its adapter's status, which can also be QueueFull. Only a Ready request can wait for a lease.
Result
ClaimLease(resources::Manager& inoutManager, resources::RequestHandle request, resources::Lease& outLease) noexcept
{
    const resources::Status status = inoutManager.TakeLease(request, outLease);
    if (status == resources::Status::Ok)
    {
        return Result::Success;
    }
    if (status == resources::Status::Pending)
    {
        return Result::Pending;
    }
    resources::RequestInfo info;
    const bool isWaiting = status == resources::Status::QueueFull &&
                           inoutManager.GetRequest(request, info) == resources::Status::Ok &&
                           info.State == resources::RequestState::Ready;
    return isWaiting == true ? Result::Budget : Result::Resource;
}

// Storage and budget failures are transient. Report Terrain only when the range or its collision needs repair.
Result MapStreamStatus(StreamStatus status) noexcept
{
    switch (status)
    {
        case StreamStatus::Success:
            return Result::Success;
        case StreamStatus::AllocationFailed:
            return Result::Allocation;
        case StreamStatus::BudgetExceeded:
            return Result::Budget;
        case StreamStatus::Pending:
        case StreamStatus::InvalidArgument:
        case StreamStatus::Stale:
        case StreamStatus::Malformed:
        case StreamStatus::CollisionFailed:
        case StreamStatus::NotResident:
            break;
    }
    return Result::Terrain;
}

struct Demand final
{
    Bounds Player;
    BorrowedView<const Bounds> Views;

    [[nodiscard]] bool IsVisible(const Bounds& bounds) const noexcept
    {
        for (const Bounds& view : Views)
        {
            if (Intersects(view, bounds) == true)
            {
                return true;
            }
        }
        return false;
    }
};

struct Membership final
{
    bool IsSelected = false;
    bool IsPhysical = false;
};

struct ResourceHold final
{
    resources::RequestHandle Request;
    resources::Lease Lease;
    content::Kind Type = content::Kind::Mesh;
};

struct SavedObject final
{
    EntityId Entity;
    uint64 Mutation = 0;
};
} // namespace

struct TraversalReader::Cut final
{
    uint64 Generation = 0;
    uint64 Charge = 0;
    usize Readers = 0;
    terrain::TerrainStream Stream;
    terrain::TerrainCoverage Pin;
    Array<usize> Pages;
    Array<usize> Physical;
    Array<Array<uint8>> Storage;
    Array<plants::FoliagePageSetView> Foliage;
    Array<Membership> Members;
    Array<TraversalObject> Objects;
    resources::Manager* ManagerOrNull = nullptr;
    Array<ResourceHold> Holds;
    Array<resources::LeaseToken> Tokens;

    ~Cut() noexcept
    {
        LUDUS_ASSERT(Readers == 0);
        for (ResourceHold& hold : Holds)
        {
            if (hold.Request.Owner != 0)
            {
                static_cast<void>(ManagerOrNull->EndRequest(hold.Request));
            }
        }
    }

    Result SelectPages(const surface::TerrainManifest& manifest, const Demand& demand, TraversalBudget budget) noexcept
    {
        const surface::TerrainRevisionLayout& layout = manifest.GetLayout();
        const float64 edge = static_cast<float64>(layout.SpacingMetres) * layout.CellsPerPage;
        const float64 x = static_cast<float64>(layout.FirstPage.X) * edge;
        const float64 z = static_cast<float64>(layout.FirstPage.Z) * edge;
        if (demand.Player.MinimumX < x || demand.Player.MinimumZ < z ||
            demand.Player.MaximumX > x + layout.PagesX * edge || demand.Player.MaximumZ > z + layout.PagesZ * edge)
        {
            return Result::Invalid;
        }
        usize index = 0;
        for (const surface::TerrainPageRecord& page : manifest.GetPageRecords())
        {
            const float64 left = static_cast<float64>(page.Address.X) * edge;
            const float64 nearZ = static_cast<float64>(page.Address.Z) * edge;
            const Bounds bounds{left, nearZ, left + edge, nearZ + edge};
            const bool isPhysical = Intersects(demand.Player, bounds);
            if (isPhysical == true || demand.IsVisible(bounds) == true)
            {
                if (Pages.GetSize() == budget.Pages || page.ByteSize > budget.Bytes - Charge)
                {
                    return Result::Budget;
                }
                Charge += page.ByteSize;
                if (Pages.TryAdd(index) == false || (isPhysical == true && Physical.TryAdd(index) == false))
                {
                    return Result::Allocation;
                }
            }
            ++index;
        }
        if (Physical.IsEmpty() == true)
        {
            return Result::Invalid;
        }
        return Storage.TryResize(Pages.GetSize()) == true && Foliage.TryResize(Pages.GetSize()) == true
                   ? Result::Success
                   : Result::Allocation;
    }

    Result SelectObjects(const cells::WorldCellManifestView& manifest,
                         const Demand& demand,
                         TraversalBudget budget,
                         Array<uint8>& outRequired) noexcept
    {
        if (Members.TryResize(manifest.GetObjectCount()) == false ||
            outRequired.TryResize(manifest.GetDependencyCount(), 0) == false)
        {
            return Result::Allocation;
        }
        for (usize index = 0; index < manifest.GetCellCount(); ++index)
        {
            cells::WorldCell cell;
            if (manifest.TryGetCell(index, cell) != cells::WorldCellStatus::Ok)
            {
                return Result::Invalid;
            }
            const bool isPhysical = Intersects(cell.Bounds, demand.Player);
            if (isPhysical == false && demand.IsVisible(cell.Bounds) == false)
            {
                continue;
            }
            for (usize ordinal = 0; ordinal < cell.EntryCount; ++ordinal)
            {
                cells::WorldCellEntry entry;
                if (manifest.TryGetEntry(cell.FirstEntry + ordinal, entry) != cells::WorldCellStatus::Ok)
                {
                    return Result::Invalid;
                }
                Membership& member = Members[entry.Object];
                member.IsSelected = true;
                member.IsPhysical = member.IsPhysical == true || isPhysical == true;
            }
        }
        for (uint32 index = 0; index < manifest.GetObjectCount(); ++index)
        {
            cells::WorldCellObject object;
            if (manifest.TryGetObject(index, object) != cells::WorldCellStatus::Ok)
            {
                return Result::Invalid;
            }
            Membership& member = Members[index];
            if (object.Residency != cells::WorldCellResidency::Cell)
            {
                member = {true, true};
            }
            if (member.IsSelected == false)
            {
                continue;
            }
            if (Objects.GetSize() == budget.Objects)
            {
                return Result::Budget;
            }
            if (Objects.TryAdd(TraversalObject{ .Object = index, .IsPhysical = member.IsPhysical }) == false)
            {
                return Result::Allocation;
            }
            for (usize ordinal = 0; ordinal < object.UseCount; ++ordinal)
            {
                cells::WorldCellDependencyUse use;
                if (manifest.TryGetObjectUse(object.FirstUse + ordinal, use) != cells::WorldCellStatus::Ok)
                {
                    return Result::Invalid;
                }
                if (use.Level == cells::WorldCellDependencyLevel::Required)
                {
                    outRequired[use.Dependency] = 1;
                }
            }
        }
        return Result::Success;
    }

    Result Acquire(const TraversalSource& source, TraversalBudget budget, BorrowedView<const uint8> required) noexcept
    {
        ManagerOrNull = source.ManagerOrNull;
        for (usize index = 0; index < required.GetSize(); ++index)
        {
            if (required[index] == 0)
            {
                continue;
            }
            cells::WorldCellDependency dependency;
            if (ManagerOrNull == nullptr || index >= source.Bindings.GetSize() ||
                source.Cells.TryGetDependency(index, dependency) != cells::WorldCellStatus::Ok ||
                source.Bindings[index].Key != dependency.Key)
            {
                return Result::Resource;
            }
            if (Holds.GetSize() == budget.Resources || dependency.Bytes > budget.Bytes - Charge)
            {
                return Result::Budget;
            }
            Charge += dependency.Bytes;
            if (Holds.TryAdd(ResourceHold{}) == false)
            {
                return Result::Allocation;
            }
            ResourceHold& hold = Holds.GetLast();
            hold.Type = source.Bindings[index].Type;
            content::ResourceId id;
            resources::AssetHandle asset;
            if (id.Set(source.Cells.GetString(dependency.Id)) == false ||
                ManagerOrNull->Resolve(id, hold.Type, asset) != resources::Status::Ok)
            {
                return Result::Resource;
            }
            const Result acquired = BeginRequest(*ManagerOrNull, source.Scope, asset, hold.Request);
            if (acquired != Result::Success)
            {
                return acquired;
            }
        }
        return Tokens.TryResize(Holds.GetSize()) == true ? Result::Success : Result::Allocation;
    }

    Result Prepare() noexcept
    {
        for (usize i = 0; i < Holds.GetSize(); ++i)
        {
            ResourceHold& hold = Holds[i];
            if (hold.Request.Owner != 0)
            {
                const Result leased = ClaimLease(*ManagerOrNull, hold.Request, hold.Lease);
                if (leased != Result::Success)
                {
                    return leased;
                }
                hold.Request = {};
                Tokens[i] = hold.Lease.Token();
            }
            const void* payloadOrNull = nullptr;
            if (ManagerOrNull->Borrow(Tokens[i], hold.Type, payloadOrNull) != resources::Status::Ok)
            {
                return Result::Resource;
            }
        }
        if (Stream.GetRevision() == 0)
        {
            const BorrowedView<const surface::TerrainPage* const> prepared = Stream.GetPreparedVisual();
            if (prepared.IsEmpty() == true)
            {
                return Result::Pending;
            }
            for (usize i = 0; i < Pages.GetSize(); ++i)
            {
                if (Foliage[i].IsValid() == false)
                {
                    return Result::Pending;
                }
                if (foliage::internal::HasContact(prepared[i]->GetTile(), Foliage[i]) == false)
                {
                    return Result::Foliage;
                }
            }
            const Result committed = MapStreamStatus(Stream.TryCommit(Generation));
            if (committed != Result::Success)
            {
                return committed;
            }
        }
        // A failed pin leaves the stream committed, so the next poll retries only the pin.
        return Pin.GetRevision() == 0 ? MapStreamStatus(Stream.TryPin(Physical.AsView(), Pin)) : Result::Success;
    }
};

struct WorldTraversal::State final
{
    using Cut = TraversalReader::Cut;
    TraversalSource Source;
    TraversalBudget Budget;
    surface::TerrainManifest Manifest;
    EntityRegistry Registry;
    Array<SavedObject> Saved;
    core::UniquePtr<Cut> Candidate;
    core::UniquePtr<Cut> Active;
    core::UniquePtr<Cut> Retiring;
    uint64 Cancelled = 0;

    Result Activate() noexcept
    {
        usize creates = 0;
        usize releases = 0;
        for (const TraversalObject& row : Candidate->Objects)
        {
            if (row.IsPhysical == true && Saved[row.Object].Entity.World == 0)
            {
                ++creates;
            }
        }
        if (Active.Get() != nullptr)
        {
            for (const TraversalObject& row : Active->Objects)
            {
                if (row.IsPhysical == true && Candidate->Members[row.Object].IsPhysical == false)
                {
                    ++releases;
                }
            }
        }
        if (Registry.CheckStructuralBudget(creates, releases) != Status::Success)
        {
            return Result::Budget;
        }
        // Preflight reserved all creates before any release. Shared rows keep their handle.
        for (TraversalObject& row : Candidate->Objects)
        {
            SavedObject& saved = Saved[row.Object];
            if (row.IsPhysical == true)
            {
                if (saved.Entity.World == 0)
                {
                    const Status created = Registry.TryCreate(saved.Entity);
                    LUDUS_REQUIRE(created == Status::Success);
                }
                row.Entity = saved.Entity;
            }
            row.Mutation = saved.Mutation;
        }
        if (Active.Get() != nullptr)
        {
            for (const TraversalObject& row : Active->Objects)
            {
                if (row.IsPhysical == true && Candidate->Members[row.Object].IsPhysical == false)
                {
                    const Status released = Registry.TryRelease(row.Entity);
                    LUDUS_REQUIRE(released == Status::Success);
                    Saved[row.Object].Entity = {};
                }
            }
            if (Active->Readers != 0)
            {
                Retiring = Move(Active);
            }
        }
        Active = Move(Candidate);
        return Result::Success;
    }
};

TraversalReader::~TraversalReader() noexcept
{
    Release();
}

void TraversalReader::Release() noexcept
{
    if (mCutOrNull != nullptr)
    {
        --mCutOrNull->Readers;
        mCutOrNull = nullptr;
    }
}

TraversalView TraversalReader::GetView() const noexcept
{
    if (mCutOrNull == nullptr)
    {
        return {};
    }
    const Cut& cut = *mCutOrNull;
    return {cut.Generation,
            cut.Objects.AsView(),
            cut.Stream.GetActiveVisual(),
            cut.Foliage.AsView(),
            &cut.Pin,
            cut.Tokens.AsView()};
}

WorldTraversal::WorldTraversal() noexcept = default;
WorldTraversal::~WorldTraversal() noexcept = default;

Result WorldTraversal::TryInitialize(const TraversalSource& source, TraversalBudget budget) noexcept
{
    if (mState.Get() != nullptr || source.Cells.IsValid() == false || source.Terrain.IsValid() == false ||
        source.Domain == 0 || source.Bindings.IsValid() == false || budget.Objects == 0 || budget.Pages == 0 ||
        budget.Bytes == 0 || budget.CellsPerPage == 0 || budget.CellsPerPage > surface::MAX_TERRAIN_TILE_AXIS_CELLS)
    {
        return Result::Invalid;
    }
    core::UniquePtr<State> state;
    state.Reset(new (std::nothrow) State);
    if (state.Get() == nullptr)
    {
        return Result::Allocation;
    }
    const surface::TerrainCookStatus parsed = surface::TryReadTerrainManifest(source.Terrain, state->Manifest);
    if (parsed != surface::TerrainCookStatus::Success)
    {
        return parsed == surface::TerrainCookStatus::AllocationFailed ? Result::Allocation : Result::Terrain;
    }
    if (state->Manifest.GetLayout().CellsPerPage > budget.CellsPerPage)
    {
        return Result::Budget;
    }
    const uint32 count = source.Cells.GetObjectCount();
    if (state->Saved.TryResize(count) == false ||
        state->Registry.TryInitialize(count == 0 ? 1 : count) != Status::Success)
    {
        return Result::Allocation;
    }
    state->Source = source;
    state->Budget = budget;
    mState = Move(state);
    return Result::Success;
}

Result WorldTraversal::TryBegin(Bounds player, BorrowedView<const Bounds> views, uint64& outGeneration) noexcept
{
    if (mState.Get() == nullptr || IsValid(player) == false || views.IsValid() == false)
    {
        return Result::Invalid;
    }
    for (const Bounds& view : views)
    {
        if (IsValid(view) == false)
        {
            return Result::Invalid;
        }
    }
    Collect();
    State& state = *mState;
    TraversalBudget available = state.Budget;
    const TraversalTrace trace = GetTrace();
    available.Bytes -= trace.LiveBytes + trace.RetiringBytes + trace.PendingBytes;
    core::UniquePtr<TraversalReader::Cut> next;
    next.Reset(new (std::nothrow) TraversalReader::Cut);
    if (next.Get() == nullptr)
    {
        return Result::Allocation;
    }
    const Demand demand{player, views};
    Array<uint8> required;
    Result result = next->SelectPages(state.Manifest, demand, available);
    if (result == Result::Success)
    {
        result = next->SelectObjects(state.Source.Cells, demand, available, required);
    }
    if (result == Result::Success)
    {
        result = next->Acquire(state.Source, available, required.AsView());
    }
    if (result != Result::Success)
    {
        return result;
    }
    result = MapStreamStatus(next->Stream.TryInitialize(next->Pages.GetSize(), available.CellsPerPage));
    if (result == Result::Success)
    {
        result = MapStreamStatus(next->Stream.TryBegin(state.Source.Terrain,
                                                       {next->Pages.AsView(), next->Physical.AsView()},
                                                       next->Generation));
    }
    if (result != Result::Success)
    {
        return result;
    }
    if (state.Candidate.Get() != nullptr)
    {
        ++state.Cancelled;
    }
    outGeneration = next->Generation;
    state.Candidate = Move(next);
    return Result::Success;
}

Result WorldTraversal::GetNext(terrain::TerrainPageRequest& outRequest) const noexcept
{
    if (mState.Get() == nullptr || mState->Candidate.Get() == nullptr)
    {
        return Result::Stale;
    }
    if (mState->Candidate->Stream.GetRevision() != 0)
    {
        // The stream already committed this cut, and only its collision pin awaits a retry.
        return Result::Success;
    }
    const StreamStatus status = mState->Candidate->Stream.GetNext(outRequest);
    return status == StreamStatus::Pending ? Result::Pending
                                           : (status == StreamStatus::Success ? Result::Success : Result::Stale);
}

Result WorldTraversal::TrySupply(terrain::TerrainPageRequest request, Bytes bytes) noexcept
{
    if (mState.Get() == nullptr || mState->Candidate.Get() == nullptr ||
        request.Generation != mState->Candidate->Generation)
    {
        return Result::Stale;
    }
    const StreamStatus status = mState->Candidate->Stream.TrySupply(request, bytes);
    return status == StreamStatus::Stale ? Result::Stale : MapStreamStatus(status);
}

BorrowedView<const usize> WorldTraversal::GetPages() const noexcept
{
    return mState.Get() != nullptr && mState->Candidate.Get() != nullptr ? mState->Candidate->Pages.AsView()
                                                                         : BorrowedView<const usize>{};
}

Result WorldTraversal::TrySupplyFoliage(TraversalFoliageRequest request, Bytes bytes) noexcept
{
    const uint64 generation = request.Generation;
    const usize ordinal = request.Ordinal;
    if (mState.Get() == nullptr || mState->Candidate.Get() == nullptr || generation != mState->Candidate->Generation)
    {
        return Result::Stale;
    }
    TraversalReader::Cut& cut = *mState->Candidate;
    if (ordinal >= cut.Pages.GetSize() || bytes.IsValid() == false)
    {
        return Result::Invalid;
    }
    if (cut.Foliage[ordinal].IsValid() == true)
    {
        return Result::Stale;
    }
    const TraversalTrace trace = GetTrace();
    if (bytes.GetSize() > mState->Budget.Bytes - trace.LiveBytes - trace.RetiringBytes - trace.PendingBytes ||
        bytes.GetSize() > content::foliage_format::MAX_PAGE_SET_BYTES)
    {
        return Result::Budget;
    }
    Array<uint8> storage;
    if (storage.TryAddRange(bytes) == false)
    {
        return Result::Allocation;
    }
    plants::FoliagePageDiagnostic diagnostic;
    plants::FoliagePageSetView tile;
    if (plants::ReadFoliagePageSet(storage.AsView(),
                                   {mState->Source.Domain, mState->Manifest.GetLayout().Revision},
                                   { .MaximumPages = 1 },
                                   tile,
                                   diagnostic) != plants::FoliagePageStatus::Ok ||
        tile.GetPageCount() != 1)
    {
        return Result::Foliage;
    }
    cut.Charge += bytes.GetSize();
    cut.Storage[ordinal] = Move(storage);
    cut.Foliage[ordinal] = tile;
    return Result::Success;
}

Result WorldTraversal::TryCommit(uint64 generation) noexcept
{
    if (mState.Get() == nullptr || mState->Candidate.Get() == nullptr || generation != mState->Candidate->Generation)
    {
        return Result::Stale;
    }
    Collect();
    if (mState->Retiring.Get() != nullptr && mState->Active->Readers != 0)
    {
        return Result::Budget;
    }
    const Result result = mState->Candidate->Prepare();
    return result == Result::Success ? mState->Activate() : result;
}

void WorldTraversal::Cancel(uint64 generation) noexcept
{
    if (mState.Get() != nullptr && mState->Candidate.Get() != nullptr && generation == mState->Candidate->Generation)
    {
        mState->Candidate.Reset();
        ++mState->Cancelled;
    }
}

bool WorldTraversal::TryRead(TraversalReader& outReader) noexcept
{
    if (mState.Get() == nullptr || mState->Active.Get() == nullptr || outReader.mCutOrNull != nullptr)
    {
        return false;
    }
    outReader.mCutOrNull = mState->Active.Get();
    ++outReader.mCutOrNull->Readers;
    return true;
}

bool WorldTraversal::TrySave(EntityId entity, uint64 value) noexcept
{
    if (mState.Get() == nullptr || mState->Active.Get() == nullptr || mState->Registry.IsActive(entity) == false)
    {
        return false;
    }
    for (const TraversalObject& row : mState->Active->Objects)
    {
        if (row.Entity == entity)
        {
            mState->Saved[row.Object].Mutation = value;
            return true;
        }
    }
    return false;
}

void WorldTraversal::Collect() noexcept
{
    if (mState.Get() != nullptr && mState->Retiring.Get() != nullptr && mState->Retiring->Readers == 0)
    {
        mState->Retiring.Reset();
    }
}

TraversalTrace WorldTraversal::GetTrace() const noexcept
{
    TraversalTrace trace;
    if (mState.Get() != nullptr)
    {
        const State& state = *mState;
        trace.LiveBytes = state.Active.Get() == nullptr ? 0 : state.Active->Charge;
        trace.PendingBytes = state.Candidate.Get() == nullptr ? 0 : state.Candidate->Charge;
        trace.RetiringBytes = state.Retiring.Get() == nullptr ? 0 : state.Retiring->Charge;
        trace.Cancelled = state.Cancelled;
    }
    return trace;
}
} // namespace ludus::gameplay::world
