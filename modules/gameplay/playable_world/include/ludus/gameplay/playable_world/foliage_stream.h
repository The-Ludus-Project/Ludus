#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/pointer.hpp>

#include <ludus/content/foliage_pages/foliage_pages.h>
#include <ludus/gameplay/physics/interactive_tree.h>
#include <ludus/gameplay/terrain/terrain_stream.h>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/lifetime.h>

namespace ludus::gameplay::foliage
{
/// Payload ceilings per World. Terrain CPU storage uses TerrainStream's separate slot and cell limits.
/// Each generation pays for encoded tiles, extracted stands, terrain buffers and instance rows.
/// Excludes shared species assets, fixed metadata, temporary mesh conversion and driver storage.
struct FoliageStreamBudget final
{
    foundation::usize ActiveBytes = 0;    ///< Largest publishable cut.
    foundation::usize CandidateBytes = 0; ///< Maximum replacement under construction.
    foundation::usize UploadBytes = 0;    ///< Maximum terrain and instance bytes per preparation.
    foundation::usize RetiredBytes = 0;   ///< Maximum previous cut held for completion. Zero requires draining first.
};

/// Fixed limits and identity for one World session.
struct FoliageStreamConfiguration final
{
    foundation::uint64 Domain = 0;       ///< Persistent, nonzero domain shared by every LUFOL tile.
    foundation::usize Slots = 0;         ///< Terrain slots for active, incoming and pinned pages together.
    foundation::uint32 MaximumCells = 0; ///< Maximum terrain page edge in cells.
    FoliageStreamBudget Budget{};        ///< Foliage and render payload limits.
};

/// Address of one tile within an ordered visual demand. Preserve it across asynchronous reads.
struct FoliageTileRequest final
{
    foundation::uint64 Generation = 0; ///< Ticket returned by TryBegin.
    foundation::usize Ordinal = 0;     ///< Zero-based position in the requested visual list.
};

/// A ready World mesh part. Supply every part of each resident variant. The stream assigns source IDs.
struct FoliagePart final
{
    foundation::uint64 SpeciesKey = 0;    ///< Persistent asset key in each tile.
    foundation::uint16 Variant = 0;       ///< Mesh variant within this species.
    graphics::renderer::SceneItem Item{}; ///< Identity transform and no stand. Keep assets live through preparation.
    bool IsCosmetic = false;              ///< Allow the renderer's camera density reduction.
};

/// Frozen presentation inputs for one generation. Keep inputs unchanged while polling.
/// The lattice and terrain share sample (0,0) at World zero. Use conventional depth for Submit.
struct FoliageStreamView final
{
    foundation::BorrowedView<const FoliagePart> Parts; ///< Borrowed during preparation.
    graphics::renderer::FlatMaterial Ground{};         ///< Full-detail terrain surface.
    graphics::renderer::ViewDescription Camera{};      ///< World camera for this cut.
    TreeFrame Tree{}; ///< Latest committed overlay, or empty for decorative Worlds. Checked again on each poll.
};

/// Accepted or pending coverage. Counts include authored empty tiles.
struct FoliageCoverage final
{
    foundation::uint64 Generation = 0; ///< Unique terrain ticket, zero when empty.
    foundation::uint64 Revision = 0;   ///< Manifest revision shared by every tile.
    foundation::usize Requested = 0;   ///< Visual terrain tiles.
    foundation::usize Resident = 0;    ///< Validated LUFOL tiles.
    foundation::usize Omitted = 0;     ///< Explicitly waived cosmetic tiles.
    foundation::usize Bytes = 0;       ///< Charged generation payload in bytes.
    foundation::usize UploadBytes = 0; ///< Charged GPU buffers including all visible instances.
    foundation::usize Placements = 0;  ///< Extracted roots after suppression, counted once per mesh part.
};

/// Single owner on the World and device thread. Call between frames at structural Commit.
/// One independently encoded LUFOL page per visual terrain tile, in the same signed grid.
/// A single prepared World view owns both products. Destroy or Disconnect before renderer reset.
/// Release collision pins before destruction.
class FoliageStream final
{
public:
    /// Empty until initialized.
    FoliageStream() noexcept;
    /// Release ownership. Submitted native uses remain protected by the RHI.
    ~FoliageStream() noexcept;
    /// Each stream owns unique terrain slots and GPU handles.
    FoliageStream(const FoliageStream&) = delete;
    /// Outstanding tickets and pins cannot be transferred.
    FoliageStream& operator=(const FoliageStream&) = delete;

    /// Reserve terrain slots once for a nonzero persistent domain. Failure permits retry.
    [[nodiscard]] terrain::TerrainStreamStatus TryInitialize(const FoliageStreamConfiguration& configuration) noexcept;
    /// Borrow the ready renderer and its device through Disconnect. Use a fresh binding after device loss.
    [[nodiscard]] bool TryConnect(graphics::renderer::Renderer& inoutRenderer,
                                  graphics::rhi::DeviceHandle device) noexcept;
    /// Cancel uncommitted work and drop device handles, retaining accepted CPU data for recovery.
    void Disconnect() noexcept;
    /// Supersede preparation on success only. Visual order sets priority. Only the suffix after requiredTiles
    /// may be omitted. Supply physical demand independently, including off-camera simulation pages.
    [[nodiscard]] terrain::TerrainStreamStatus TryBegin(foundation::BorrowedView<const foundation::uint8> manifest,
                                                        terrain::TerrainDemand demand,
                                                        foundation::usize requiredTiles,
                                                        foundation::uint64& outGeneration) noexcept;
    /// Read the next exact terrain range, or Success when all terrain is ready.
    [[nodiscard]] terrain::TerrainStreamStatus GetNext(terrain::TerrainPageRequest& outRequest) const noexcept;
    /// Consume one terrain range on the owner thread. A stale completion changes nothing.
    [[nodiscard]] terrain::TerrainStreamStatus
    TrySupply(terrain::TerrainPageRequest request, foundation::BorrowedView<const foundation::uint8> bytes) noexcept;
    /// Copy one validated LUFOL tile by visual ordinal, in any completion order. Empty bytes explicitly
    /// omit an optional tile. Rejected inputs leave the slot open for retry.
    [[nodiscard]] terrain::TerrainStreamStatus
    TrySupplyFoliage(FoliageTileRequest request, foundation::BorrowedView<const foundation::uint8> bytes) noexcept;
    /// Poll without waiting. Ready commits both products together. Pending retains the drawable pair.
    /// InvalidHandle rejects superseded tickets. On capacity pressure drain retirement or narrow demand.
    /// After Disconnect and reconnection pass the active generation to reconstruct without I/O.
    [[nodiscard]] graphics::rhi::RasterStatus TryPublish(foundation::uint64 generation,
                                                         const FoliageStreamView& view) noexcept;
    /// Submit only the last accepted view and track even partial GPU use. Set the frame target first.
    [[nodiscard]] graphics::rhi::RasterStatus Submit(graphics::rhi::SurfaceHandle surface) noexcept;
    /// Poll the oldest retained submission. Call between frames to release completed leases.
    [[nodiscard]] graphics::rhi::RasterStatus Retire() noexcept;
    /// Discard the pending request and invalidate its outstanding completions.
    void Cancel() noexcept;
    /// Resolve an overlay before extraction from the candidate's own bytes. Null for stale tickets,
    /// missing terrain, omitted tiles or failed contact. Borrow until begin, cancel, disconnect or commit.
    [[nodiscard]] const content::foliage_pages::FoliagePageSetView*
    GetPreparedTileOrNull(FoliageTileRequest request) const noexcept;
    /// Borrow a committed tile until replacement. Null for missing or omitted ordinals.
    [[nodiscard]] const content::foliage_pages::FoliagePageSetView*
    GetTileOrNull(foundation::usize ordinal) const noexcept;
    /// Borrow committed terrain pages in visual order until replacement.
    [[nodiscard]] foundation::BorrowedView<const content::terrain::TerrainPage* const> GetTerrain() const noexcept;
    /// Acquire independent simulation coverage using manifest indices.
    [[nodiscard]] terrain::TerrainStreamStatus TryPin(foundation::BorrowedView<const foundation::usize> indices,
                                                      terrain::TerrainCoverage& outCoverage) noexcept;
    /// Last successful publication. Survives device loss.
    [[nodiscard]] FoliageCoverage GetActive() const noexcept;
    /// In-progress reads and preparation, empty after commit or cancellation.
    [[nodiscard]] FoliageCoverage GetCandidate() const noexcept;
    /// Payload retained until completion, zero after successful retirement.
    [[nodiscard]] foundation::usize GetRetiredBytes() const noexcept;

private:
    struct State;
    foundation::core::UniquePtr<State> mState;
};
} // namespace ludus::gameplay::foliage
