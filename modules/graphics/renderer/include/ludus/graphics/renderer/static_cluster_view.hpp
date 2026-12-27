#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/array.hpp>

#include <ludus/content/world_cells/static_clusters.h>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/raster.h>

namespace ludus::graphics::renderer
{
/// Loader state before the renderer checks the selected mesh incarnation.
enum class ClusterAssetState : foundation::uint8
{
    Pending, ///< Request outstanding. Retry after the upload advances.
    Ready,   ///< The corresponding SceneItem handle can be submitted.
    Failed,  ///< Repair or retry the named source before publishing this cut.
};

/// One dependency in StaticClusterTree::GetMembers() order.
struct StaticClusterBinding final
{
    SceneItem Item{}; ///< Opaque source. Geometry supplies detail and LodGeometry supplies the cluster instance.
    ClusterAssetState Detail = ClusterAssetState::Pending; ///< Availability of Geometry.
    ClusterAssetState Coarse = ClusterAssetState::Pending; ///< Availability of LodGeometry.
};

/// Selection diagnostics for one attempted publication. Only Ready describes the new snapshot.
struct StaticClusterReport final
{
    foundation::uint32 Clusters = 0;      ///< Number of selected coarse groups before instancing and culling.
    foundation::uint32 Details = 0;       ///< Number of selected full meshes.
    foundation::float64 ErrorPixels = 0;  ///< Largest projected per-axis error bound of a selected coarse group.
    foundation::uint64 BlockedSource = 0; ///< First unavailable source, zero for success or a scene-level failure.
    bool IsCoarseBlocked = false;         ///< Whether BlockedSource needs its coarse mesh.
};

/// Independent hysteresis and reusable candidate storage for one camera. Use on the renderer owner thread.
/// Pair each instance with one caller-owned Snapshot, initially empty. Release the final snapshot through
/// Renderer::Release and discard the view together with it.
class StaticClusterView final
{
public:
    /// Select a complete cut, then create or replace inoutSnapshot between frames. Use the same WorldToClip,
    /// viewport and camera for PrepareView. Shadow and reference views and disabled LOD select full detail.
    /// @param inoutRenderer Owner of the borrowed mesh and material handles. Needs a spare snapshot slot.
    /// @param tree Cooked in the coordinate frame of the supplied items and camera.
    /// @param bindings Members in tree order, matching SourceId. Borrowed only during this call. Ordinary
    /// per-item LOD fields are superseded by cluster selection. The selected handles are retained by the snapshot.
    /// @param view Supplies LodWidth, LodHeight and LodHysteresis for the physical viewport.
    /// @param errorPixels Positive finite projected error target in pixels, before applying hysteresis.
    /// @param inoutSnapshot Previous accepted scene or empty on the first call.
    /// @param outReport Receives attempted selection and any blocked dependency.
    /// @param otherItems Ordinary items outside the hierarchy, copied after the cluster instances. Use
    /// distinct source IDs. These items retain their own LOD policy and participate in the same transaction.
    /// @return Ready on publication, NotReady or Failed for unavailable assets, otherwise an admission
    /// error. All non-Ready results preserve the previous snapshot and hysteresis. Start with resident
    /// coarse coverage before approaching if detail loads asynchronously.
    [[nodiscard]] rhi::RasterStatus Publish(Renderer& inoutRenderer,
                                            const content::world_cells::StaticClusterTree& tree,
                                            foundation::BorrowedView<const StaticClusterBinding> bindings,
                                            const ViewDescription& view,
                                            foundation::float64 errorPixels,
                                            Snapshot& inoutSnapshot,
                                            StaticClusterReport& outReport,
                                            foundation::BorrowedView<const SceneItem> otherItems = {}) noexcept;

    /// Reserved CPU bytes for the two cuts and staging items, excluding allocator overhead.
    [[nodiscard]] foundation::usize GetStorageBytes() const noexcept;

private:
    foundation::Array<SceneItem> mItems;
    foundation::Array<foundation::uint8> mPrevious;
    foundation::Array<foundation::uint8> mCandidate;
    content::Digest mManifest{};
    bool mHasSnapshot = false;
};
} // namespace ludus::graphics::renderer
