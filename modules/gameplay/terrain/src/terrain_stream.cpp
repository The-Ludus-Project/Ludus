#include <ludus/gameplay/terrain/terrain_stream.h>

#include <ludus/content/terrain/terrain_surface.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/identity/lifetime.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/physics/collision/status.h>

namespace ludus::gameplay::terrain
{
using namespace foundation;
namespace terrain = content::terrain;
namespace collision = physics::collision;
namespace
{
using Status = TerrainStreamStatus;

Status CookShape(const terrain::TerrainTile& tile, collision::TriangleMesh& outMesh) noexcept
{
    const terrain::TerrainTileDescription description = tile.GetDescription();
    terrain::TerrainSampleAddress origin;
    const terrain::TerrainTileMeshCounts counts = terrain::GetTerrainTileMeshCounts(tile);
    Array<math::Vector3d> precise;
    Array<math::Vector3> positions;
    Array<uint32> indices;
    if (precise.TryResize(counts.Positions) == false || positions.TryResize(counts.Positions) == false ||
        indices.TryResize(counts.Indices) == false)
    {
        return Status::AllocationFailed;
    }
    if (terrain::TryGetTerrainTileOrigin(description.Address, description.CellsPerSide, origin) !=
            terrain::TerrainTileStatus::Success ||
        terrain::TryExportTerrainTileMesh(tile, origin, precise.AsView(), indices.AsView()) !=
            terrain::TerrainTileStatus::Success)
    {
        return Status::CollisionFailed;
    }
    constexpr float64 MAX_COORDINATE_METRES = static_cast<float64>(collision::MAX_COORDINATE_METERS);
    for (usize index = 0; index < precise.GetSize(); ++index)
    {
        const math::Vector3d point = precise[index];
        if (point.X > MAX_COORDINATE_METRES || point.Z > MAX_COORDINATE_METRES ||
            math::Abs(point.Y) > MAX_COORDINATE_METRES)
        {
            return Status::CollisionFailed;
        }
        positions[index] = {static_cast<float32>(point.X),
                            static_cast<float32>(point.Y),
                            static_cast<float32>(point.Z)};
    }
    const collision::TriangleMeshCookResult result =
        collision::TriangleMesh::TryCook({positions.AsView(), indices.AsView()}, {}, outMesh);
    if (result.Result == collision::Status::AllocationFailure)
    {
        return Status::AllocationFailed;
    }
    return result.Result == collision::Status::Success ? Status::Success : Status::CollisionFailed;
}
} // namespace

TerrainStream::~TerrainStream() noexcept
{
    for ([[maybe_unused]] const Slot& slot : mSlots)
    {
        LUDUS_ASSERT(slot.Pins == 0);
    }
}

Status TerrainStream::TryInitialize(usize slots, uint32 maximumCells) noexcept
{
    if (mSlots.IsEmpty() == false || slots == 0 || maximumCells == 0 ||
        maximumCells > terrain::MAX_TERRAIN_TILE_AXIS_CELLS)
    {
        return Status::InvalidArgument;
    }
    mMaximumCells = maximumCells;
    return mSlots.TryResize(slots) == true ? Status::Success : Status::AllocationFailed;
}

Status TerrainStream::prepareCollision(Slot& inoutSlot, TerrainStreamTrace& inoutTrace) noexcept
{
    const uint64 start = time::NowTicks();
    const Status result = CookShape(inoutSlot.Page.GetTile(), inoutSlot.Mesh);
    inoutTrace.CollisionNanoseconds += time::NowTicks() - start;
    return result;
}

Status
TerrainStream::TryBegin(BorrowedView<const uint8> manifestBytes, TerrainDemand demand, uint64& outGeneration) noexcept
{
    if (mSlots.IsEmpty() == true || demand.Visual.IsValid() == false || demand.Physical.IsValid() == false ||
        (demand.Visual.IsEmpty() == true && demand.Physical.IsEmpty() == true))
    {
        return Status::InvalidArgument;
    }
    terrain::TerrainManifest manifest;
    const terrain::TerrainCookStatus parsed = terrain::TryReadTerrainManifest(manifestBytes, manifest);
    if (parsed != terrain::TerrainCookStatus::Success)
    {
        return parsed == terrain::TerrainCookStatus::AllocationFailed ? Status::AllocationFailed : Status::Malformed;
    }
    const Fingerprint128 identity = StableFingerprint128(MakeSpan(manifestBytes));
    const uint64 revision = manifest.GetLayout().Revision;
    if (revision == 0 || revision < mRevision || (revision == mRevision && identity != mCommitted) ||
        (mPending.IsEmpty() == false && (revision < mPending.GetLayout().Revision ||
                                         (revision == mPending.GetLayout().Revision && identity != mIdentity))))
    {
        return Status::Stale;
    }
    if (manifest.GetLayout().CellsPerPage > mMaximumCells || demand.Visual.GetSize() > mSlots.GetSize() ||
        demand.Physical.GetSize() > mSlots.GetSize())
    {
        return Status::BudgetExceeded;
    }
    Array<Selection> plan;
    Visual prepared;
    Array<uint8> reserved;
    if (plan.TryEnsureCapacity(mSlots.GetSize()) == false || reserved.TryResize(mSlots.GetSize(), 0) == false ||
        prepared.TryResize(demand.Visual.GetSize(), nullptr) == false)
    {
        return Status::AllocationFailed;
    }
    const auto add = [&](usize index, bool isPhysical) noexcept {
        if (index >= manifest.GetPageRecords().GetSize())
        {
            return Status::InvalidArgument;
        }
        for (Selection& entry : plan)
        {
            if (entry.Index == index)
            {
                if (isPhysical == false || entry.IsPhysical == true)
                {
                    return Status::InvalidArgument;
                }
                entry.IsPhysical = true;
                return Status::Success;
            }
        }
        if (plan.GetSize() == mSlots.GetSize())
        {
            return Status::BudgetExceeded;
        }
        plan.Add(Selection{ .Index = index, .IsPhysical = isPhysical });
        return Status::Success;
    };
    for (const usize index : demand.Visual)
    {
        const Status result = add(index, false);
        if (result != Status::Success)
        {
            return result;
        }
    }
    for (const usize index : demand.Physical)
    {
        const Status result = add(index, true);
        if (result != Status::Success)
        {
            return result;
        }
    }

    // Reserve hits first so an early miss cannot displace a later hit. Nothing active or pinned is a victim.
    TerrainStreamTrace trace;
    for (Selection& entry : plan)
    {
        for (usize index = 0; index < mSlots.GetSize(); ++index)
        {
            Slot& slot = mSlots[index];
            if (slot.Index == entry.Index && slot.Manifest == identity && slot.Page.IsEmpty() == false)
            {
                entry.StorageOrNull = &slot;
                reserved[index] = 1;
                ++trace.Hits;
                break;
            }
        }
    }
    for (Selection& entry : plan)
    {
        if (entry.StorageOrNull != nullptr)
        {
            continue;
        }
        usize victim = mSlots.GetSize();
        for (usize index = 0; index < mSlots.GetSize(); ++index)
        {
            const Slot& slot = mSlots[index];
            if (reserved[index] == 0 && slot.IsActive == false && slot.Pins == 0 &&
                (victim == mSlots.GetSize() || slot.LastUse < mSlots[victim].LastUse))
            {
                victim = index;
            }
        }
        if (victim == mSlots.GetSize())
        {
            return Status::BudgetExceeded;
        }
        reserved[victim] = 1;
        entry.StorageOrNull = &mSlots[victim];
    }
    // A late completion from another World must never match, even at the same revision and byte offset.
    uint64 generation = 0;
    if (foundation::identity::TryIssueLifetimeId(generation) != foundation::identity::LifetimeIdStatus::Success)
    {
        return Status::Stale;
    }
    // A cached visual page can fail physics admission. Finish all fallible work while the previous
    // generation still owns its ranges. Only enrich cache hits, never overwrite a planned victim here.
    for (const Selection& entry : plan)
    {
        Slot& slot = *entry.StorageOrNull;
        if (entry.IsPhysical == true && slot.Index == entry.Index && slot.Manifest == identity &&
            slot.Page.IsEmpty() == false && slot.Mesh.IsCooked() == false)
        {
            const Status result = prepareCollision(slot, trace);
            if (result != Status::Success)
            {
                return result;
            }
        }
    }
    Cancel();
    mTrace = trace;
    for (usize index = 0; index < plan.GetSize(); ++index)
    {
        const Selection& entry = plan[index];
        Slot& slot = *entry.StorageOrNull;
        if (slot.Index != entry.Index || slot.Manifest != identity)
        {
            if (slot.Page.IsEmpty() == false)
            {
                ++mTrace.Evictions;
            }
            slot = {};
            slot.Index = entry.Index;
            slot.Manifest = identity;
        }
        if (index < prepared.GetSize())
        {
            prepared[index] = &slot.Page;
        }
    }
    mIdentity = identity;
    mPending = Move(manifest);
    mPlan = Move(plan);
    mPrepared = Move(prepared);
    mGeneration = generation;
    outGeneration = generation;
    return Status::Success;
}

Status TerrainStream::GetNext(TerrainPageRequest& outRequest) const noexcept
{
    if (mPending.IsEmpty() == true)
    {
        return Status::Stale;
    }
    for (const Selection& entry : mPlan)
    {
        if (entry.StorageOrNull->Page.IsEmpty() == true)
        {
            const terrain::TerrainPageRecord& record = mPending.GetPageRecords()[entry.Index];
            outRequest = {mGeneration, entry.Index, record.ByteOffset, record.ByteSize};
            return Status::Pending;
        }
    }
    return Status::Success;
}

Status TerrainStream::TrySupply(TerrainPageRequest request, BorrowedView<const uint8> bytes) noexcept
{
    TerrainPageRequest next;
    if (GetNext(next) != Status::Pending || next != request)
    {
        return Status::Stale;
    }
    for (const Selection& entry : mPlan)
    {
        if (entry.Index != request.Index)
        {
            continue;
        }
        Slot& slot = *entry.StorageOrNull;
        const uint64 start = time::NowTicks();
        const terrain::TerrainCookStatus decoded =
            terrain::TryReadTerrainPage(mPending, request.Index, bytes, slot.Page);
        mTrace.DecodeNanoseconds += time::NowTicks() - start;
        if (decoded != terrain::TerrainCookStatus::Success)
        {
            return decoded == terrain::TerrainCookStatus::AllocationFailed ? Status::AllocationFailed
                                                                           : Status::Malformed;
        }
        ++mTrace.Reads;
        mTrace.Bytes += request.Bytes;
        if (entry.IsPhysical == true)
        {
            const Status result = prepareCollision(slot, mTrace);
            if (result != Status::Success)
            {
                slot.Page = {};
                return result;
            }
        }
        return Status::Success;
    }
    return Status::Stale;
}

BorrowedView<const terrain::TerrainPage* const> TerrainStream::GetPreparedVisual() const noexcept
{
    TerrainPageRequest next;
    return GetNext(next) == Status::Success ? mPrepared.AsView() : BorrowedView<const terrain::TerrainPage* const>{};
}

BorrowedView<const terrain::TerrainPage* const> TerrainStream::GetActiveVisual() const noexcept
{
    return mActive.AsView();
}

Status TerrainStream::TryCommit(uint64 generation) noexcept
{
    TerrainPageRequest next;
    const Status ready = GetNext(next);
    if (generation != mGeneration || ready != Status::Success)
    {
        return generation != mGeneration ? Status::Stale : ready;
    }
    for (Slot& slot : mSlots)
    {
        if (slot.IsActive == true)
        {
            ++mTrace.Retired;
        }
        slot.IsPhysical = false;
    }
    for (const Selection& entry : mPlan)
    {
        Slot& slot = *entry.StorageOrNull;
        if (slot.IsActive == true)
        {
            --mTrace.Retired;
        }
        slot.LastUse = generation;
        slot.IsPhysical = entry.IsPhysical;
    }
    for (Slot& slot : mSlots)
    {
        slot.IsActive = slot.LastUse == generation;
    }
    mActive = Move(mPrepared);
    mCommitted = mIdentity;
    mRevision = mPending.GetLayout().Revision;
    Cancel();
    return Status::Success;
}

void TerrainStream::Cancel() noexcept
{
    mPending = {};
    mPlan.Clear();
    mPrepared.Clear();
}

Status TerrainStream::TryPin(BorrowedView<const usize> indices, TerrainCoverage& outCoverage) noexcept
{
    if (indices.IsValid() == false || indices.IsEmpty() == true || outCoverage.mSlots.IsEmpty() == false)
    {
        return Status::InvalidArgument;
    }
    if (indices.GetSize() > mSlots.GetSize())
    {
        return Status::NotResident;
    }
    Array<Slot*> slots;
    if (slots.TryEnsureCapacity(indices.GetSize()) == false)
    {
        return Status::AllocationFailed;
    }
    for (const usize index : indices)
    {
        Slot* foundOrNull = nullptr;
        for (Slot& slot : mSlots)
        {
            if (slot.IsPhysical == true && slot.Index == index)
            {
                foundOrNull = &slot;
                break;
            }
        }
        if (foundOrNull == nullptr)
        {
            return Status::NotResident;
        }
        for (const Slot* existing : slots)
        {
            if (existing == foundOrNull)
            {
                return Status::InvalidArgument;
            }
        }
        slots.Add(foundOrNull);
    }
    for (Slot* slot : slots)
    {
        ++slot->Pins;
    }
    outCoverage.mSlots = Move(slots);
    outCoverage.mRevision = mRevision;
    return Status::Success;
}

TerrainCoverage::~TerrainCoverage() noexcept
{
    Release();
}

void TerrainCoverage::Release() noexcept
{
    for (TerrainStream::Slot* slot : mSlots)
    {
        --slot->Pins;
    }
    mSlots.Clear();
    mRevision = 0;
}

const terrain::TerrainPage* TerrainCoverage::GetPageOrNull(usize index) const noexcept
{
    for (const TerrainStream::Slot* slot : mSlots)
    {
        if (slot->Index == index)
        {
            return &slot->Page;
        }
    }
    return nullptr;
}

const collision::TriangleMesh* TerrainCoverage::GetMeshOrNull(usize index) const noexcept
{
    for (const TerrainStream::Slot* slot : mSlots)
    {
        if (slot->Index == index)
        {
            return &slot->Mesh;
        }
    }
    return nullptr;
}
} // namespace ludus::gameplay::terrain
