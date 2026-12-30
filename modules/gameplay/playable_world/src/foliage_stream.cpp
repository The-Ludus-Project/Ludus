#include <ludus/gameplay/playable_world/foliage_stream.h>

#include "internal/foliage_frame.h"
#include <ludus/content/foliage_format/lufol.h>

#include <new>

namespace ludus::gameplay::foliage
{
using namespace foundation;
namespace pages = content::foliage_pages;
namespace rhi = graphics::rhi;
using Status = terrain::TerrainStreamStatus;
using Raster = rhi::RasterStatus;
using internal::FoliageFrame;
using internal::Preparation;

struct FoliageStream::State final
{
    terrain::TerrainStream Terrain;
    FoliageStreamBudget Budget;
    uint64 Domain = 0;
    usize Slots = 0;
    graphics::renderer::Renderer* RendererOrNull = nullptr;
    rhi::DeviceHandle Device;
    FoliageFrame Candidate;
    FoliageFrame Active;
    FoliageFrame Retired;

    void Discard(FoliageFrame& inoutFrame) noexcept
    {
        if (RendererOrNull != nullptr)
        {
            inoutFrame.Release(*RendererOrNull);
        }
        inoutFrame = {};
    }
};

FoliageStream::FoliageStream() noexcept = default;

FoliageStream::~FoliageStream() noexcept
{
    Disconnect();
}

Status FoliageStream::TryInitialize(const FoliageStreamConfiguration& configuration) noexcept
{
    if (configuration.Domain == 0 || mState.Get() != nullptr || configuration.Budget.ActiveBytes == 0 ||
        configuration.Budget.CandidateBytes == 0 || configuration.Budget.UploadBytes == 0)
    {
        return Status::InvalidArgument;
    }
    core::UniquePtr<State> state;
    state.Reset(new (std::nothrow) State);
    if (state.Get() == nullptr)
    {
        return Status::AllocationFailed;
    }
    const Status result = state->Terrain.TryInitialize(configuration.Slots, configuration.MaximumCells);
    if (result == Status::Success)
    {
        state->Budget = configuration.Budget;
        state->Domain = configuration.Domain;
        state->Slots = configuration.Slots;
        mState = Move(state);
    }
    return result;
}

bool FoliageStream::TryConnect(graphics::renderer::Renderer& inoutRenderer, rhi::DeviceHandle device) noexcept
{
    if (mState.Get() == nullptr || mState->RendererOrNull != nullptr)
    {
        return false;
    }
    mState->RendererOrNull = &inoutRenderer;
    mState->Device = device;
    return true;
}

void FoliageStream::Disconnect() noexcept
{
    Cancel();
    if (mState.Get() != nullptr && mState->RendererOrNull != nullptr)
    {
        mState->Discard(mState->Retired);
        mState->Active.Release(*mState->RendererOrNull);
        mState->RendererOrNull = nullptr;
    }
}

void FoliageStream::Cancel() noexcept
{
    if (mState.Get() != nullptr)
    {
        mState->Terrain.Cancel();
        mState->Discard(mState->Candidate);
    }
}

Status FoliageStream::TryBegin(BorrowedView<const uint8> manifest,
                               terrain::TerrainDemand demand,
                               usize requiredTiles,
                               uint64& outGeneration) noexcept
{
    const usize count = demand.Visual.GetSize();
    if (mState.Get() == nullptr || count == 0 || requiredTiles > count)
    {
        return Status::InvalidArgument;
    }
    if (count > mState->Slots)
    {
        return Status::BudgetExceeded;
    }
    Array<internal::Tile> tiles;
    if (tiles.TryResize(count) == false)
    {
        return Status::AllocationFailed;
    }
    const Status result = mState->Terrain.TryBegin(manifest, demand, outGeneration);
    if (result != Status::Success)
    {
        return result;
    }
    if (mState->Active.Phase != Preparation::Ready && mState->RendererOrNull != nullptr)
    {
        mState->Active.Release(*mState->RendererOrNull);
    }
    FoliageFrame& candidate = mState->Candidate;
    mState->Discard(candidate);
    candidate.Tiles = Move(tiles);
    candidate.Required = requiredTiles;
    candidate.Coverage.Generation = outGeneration;
    candidate.Coverage.Requested = count;
    const content::terrain::TerrainRevisionLayout* layout = mState->Terrain.GetPendingLayoutOrNull();
    LUDUS_ASSERT(layout != nullptr);
    candidate.Coverage.Revision = layout->Revision;
    return Status::Success;
}

Status FoliageStream::GetNext(terrain::TerrainPageRequest& outRequest) const noexcept
{
    return mState.Get() == nullptr ? Status::InvalidArgument : mState->Terrain.GetNext(outRequest);
}

Status FoliageStream::TrySupply(terrain::TerrainPageRequest request, BorrowedView<const uint8> bytes) noexcept
{
    return mState.Get() == nullptr ? Status::InvalidArgument : mState->Terrain.TrySupply(request, bytes);
}

Status FoliageStream::TrySupplyFoliage(FoliageTileRequest request, BorrowedView<const uint8> bytes) noexcept
{
    if (mState.Get() == nullptr || request.Generation == 0 ||
        request.Generation != mState->Candidate.Coverage.Generation)
    {
        return Status::Stale;
    }
    FoliageFrame& candidate = mState->Candidate;
    if (request.Ordinal >= candidate.Tiles.GetSize() || bytes.IsValid() == false)
    {
        return Status::InvalidArgument;
    }
    internal::Tile& tile = candidate.Tiles[request.Ordinal];
    if (tile.IsOmitted == true || tile.Pages.IsValid() == true)
    {
        return Status::Stale;
    }
    if (bytes.IsEmpty() == true)
    {
        if (request.Ordinal < candidate.Required)
        {
            return Status::InvalidArgument;
        }
        tile.IsOmitted = true;
        ++candidate.Coverage.Omitted;
        return Status::Success;
    }
    if (bytes.GetSize() > mState->Budget.CandidateBytes - candidate.EncodedBytes ||
        bytes.GetSize() > content::foliage_format::MAX_PAGE_SET_BYTES)
    {
        return Status::BudgetExceeded;
    }
    internal::Tile supplied;
    if (supplied.Bytes.TryEnsureCapacity(bytes.GetSize()) == false || supplied.Bytes.TryAddRange(bytes) == false)
    {
        return Status::AllocationFailed;
    }
    pages::FoliagePageDiagnostic diagnostic;
    const pages::FoliagePageStatus result = pages::ReadFoliagePageSet(supplied.Bytes.AsView(),
                                                                      {mState->Domain, candidate.Coverage.Revision},
                                                                      { .MaximumPages = 1 },
                                                                      supplied.Pages,
                                                                      diagnostic);
    if (result != pages::FoliagePageStatus::Ok || supplied.Pages.GetPageCount() != 1)
    {
        return result == pages::FoliagePageStatus::RevisionMismatch ? Status::Stale : Status::Malformed;
    }
    tile = Move(supplied);
    candidate.EncodedBytes += bytes.GetSize();
    candidate.Coverage.Bytes = candidate.EncodedBytes;
    ++candidate.Coverage.Resident;
    return Status::Success;
}

// Thanks to Burckhardt, Baldassin and Leijen, "Concurrent Programming with Revisions and
// Isolation Types", OOPSLA '10 §2,
// https://www.microsoft.com/en-us/research/wp-content/uploads/2016/02/revisions-oopsla2010.pdf. The owner joins
// isolated results by one terrain ticket. There is no general conflict merge.
Raster FoliageStream::TryPublish(uint64 generation, const FoliageStreamView& view) noexcept
{
    if (mState.Get() == nullptr || mState->RendererOrNull == nullptr)
    {
        return Raster::NotReady;
    }
    FoliageFrame& active = mState->Active;
    const bool isRecovery = generation != 0 && generation == active.Coverage.Generation &&
                            active.Phase != Preparation::Ready && mState->Candidate.Coverage.Generation == 0;
    FoliageFrame& frame = isRecovery == true ? active : mState->Candidate;
    if (generation == 0 || generation != frame.Coverage.Generation)
    {
        return Raster::InvalidHandle;
    }
    const internal::TerrainPages terrainPages = isRecovery == true ? GetTerrain() : mState->Terrain.GetPreparedVisual();
    if (terrainPages.IsEmpty() == true || frame.Coverage.Resident + frame.Coverage.Omitted != frame.Coverage.Requested)
    {
        return Raster::Pending;
    }
    const Raster ready = frame.Prepare(*mState->RendererOrNull, terrainPages, view, mState->Budget);
    if (ready != Raster::Ready && ready != Raster::Pending)
    {
        frame.Release(*mState->RendererOrNull);
    }
    if (ready != Raster::Ready || isRecovery == true)
    {
        return ready;
    }
    const bool hasSubmission = active.Completion.IsNull() == false;
    if (hasSubmission == true &&
        (mState->Retired.Coverage.Generation != 0 || active.Coverage.Bytes > mState->Budget.RetiredBytes))
    {
        return Raster::CapacityExceeded;
    }
    // No fallible work after terrain commit. The view retains the exact snapshot and its meshes.
    if (mState->Terrain.TryCommit(generation) != Status::Success)
    {
        return Raster::InvalidHandle;
    }
    if (hasSubmission == true)
    {
        mState->Retired = Move(active);
    }
    else
    {
        mState->Discard(active);
    }
    active = Move(frame);
    frame = {};
    return Raster::Ready;
}

Raster FoliageStream::Submit(rhi::SurfaceHandle surface) noexcept
{
    if (mState.Get() == nullptr || mState->Active.Phase != Preparation::Ready)
    {
        return Raster::NotReady;
    }
    rhi::SubmissionToken token;
    const Raster status = mState->RendererOrNull->Submit(mState->Active.View, surface, token);
    if (token.IsNull() == false)
    {
        // The device's ordered completion covers every earlier use of this view.
        mState->Active.Completion = token;
    }
    return status;
}

Raster FoliageStream::Retire() noexcept
{
    if (mState.Get() == nullptr || mState->RendererOrNull == nullptr)
    {
        return Raster::NotReady;
    }
    FoliageFrame& retired = mState->Retired;
    if (retired.Completion.IsNull() == false)
    {
        const Raster result = rhi::GetStatus(mState->Device, retired.Completion);
        if (result != Raster::Ready)
        {
            return result;
        }
        mState->Discard(retired);
    }
    if (mState->Active.Completion.IsNull() == false)
    {
        const Raster result = rhi::GetStatus(mState->Device, mState->Active.Completion);
        if (result != Raster::Ready)
        {
            return result;
        }
        mState->Active.Completion = {};
    }
    return Raster::Ready;
}

const pages::FoliagePageSetView* FoliageStream::GetPreparedTileOrNull(FoliageTileRequest request) const noexcept
{
    if (mState.Get() == nullptr || request.Generation == 0 ||
        request.Generation != mState->Candidate.Coverage.Generation)
    {
        return nullptr;
    }
    const internal::TerrainPages terrainPages = mState->Terrain.GetPreparedVisual();
    if (request.Ordinal >= terrainPages.GetSize())
    {
        return nullptr;
    }
    const internal::Tile& tile = mState->Candidate.Tiles[request.Ordinal];
    return tile.Pages.IsValid() == true &&
                   internal::HasContact(terrainPages[request.Ordinal]->GetTile(), tile.Pages) == true
               ? &tile.Pages
               : nullptr;
}

const pages::FoliagePageSetView* FoliageStream::GetTileOrNull(usize ordinal) const noexcept
{
    if (mState.Get() == nullptr || ordinal >= mState->Active.Tiles.GetSize())
    {
        return nullptr;
    }
    const internal::Tile& tile = mState->Active.Tiles[ordinal];
    return tile.IsOmitted == true ? nullptr : &tile.Pages;
}

internal::TerrainPages FoliageStream::GetTerrain() const noexcept
{
    return mState.Get() == nullptr ? internal::TerrainPages{} : mState->Terrain.GetActiveVisual();
}

Status FoliageStream::TryPin(BorrowedView<const usize> indices, terrain::TerrainCoverage& outCoverage) noexcept
{
    return mState.Get() == nullptr ? Status::InvalidArgument : mState->Terrain.TryPin(indices, outCoverage);
}

FoliageCoverage FoliageStream::GetActive() const noexcept
{
    return mState.Get() == nullptr ? FoliageCoverage{} : mState->Active.Coverage;
}

FoliageCoverage FoliageStream::GetCandidate() const noexcept
{
    return mState.Get() == nullptr ? FoliageCoverage{} : mState->Candidate.Coverage;
}

usize FoliageStream::GetRetiredBytes() const noexcept
{
    return mState.Get() == nullptr ? 0 : mState->Retired.Coverage.Bytes;
}
} // namespace ludus::gameplay::foliage
