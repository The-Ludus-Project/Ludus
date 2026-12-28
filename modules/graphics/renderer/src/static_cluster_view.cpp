#include <ludus/graphics/renderer/static_cluster_view.hpp>

#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/queries.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include "internal/projected_error.h"

namespace ludus::graphics::renderer
{
namespace
{
using namespace foundation;
using content::world_cells::StaticCluster;
using content::world_cells::StaticClusterTree;
using Status = rhi::RasterStatus;

constexpr usize W_ROW = 3;
constexpr usize CORNERS = 8;
constexpr usize HIGH_Z = 4;

float64 GetRowScale(const math::Matrix4& matrix, usize row) noexcept
{
    return math::Abs(static_cast<float64>(matrix.At(row, 0))) + math::Abs(static_cast<float64>(matrix.At(row, 1))) +
           math::Abs(static_cast<float64>(matrix.At(row, 2)));
}

float64 ProjectRow(const math::Matrix4& matrix, usize row, math::Vector3d pointWorld) noexcept
{
    return static_cast<float64>(matrix.At(row, 0)) * pointWorld.X +
           static_cast<float64>(matrix.At(row, 1)) * pointWorld.Y +
           static_cast<float64>(matrix.At(row, 2)) * pointWorld.Z + static_cast<float64>(matrix.At(row, W_ROW));
}

} // namespace

// For two points inside the box, delta(x/w) = (delta x - (x/w) delta w) / w'.
// Bound both ratios at the corners and the clip displacement by each row's absolute sum.
// A box reaching the eye plane must split even when its centre projects to a small footprint.
bool internal::TryGetPixelScale(math::Vector3d minimumWorld,
                                math::Vector3d maximumWorld,
                                const ViewDescription& view,
                                float64& outPixelsPerMetre) noexcept
{
    const math::Matrix4& matrix = view.WorldToClip;
    float64 minimumW = 0;
    float64 maximumX = 0;
    float64 maximumY = 0;
    for (usize corner = 0; corner < CORNERS; ++corner)
    {
        const math::Vector3d pointWorld{(corner & 1) == 0 ? minimumWorld.X : maximumWorld.X,
                                        (corner & 2) == 0 ? minimumWorld.Y : maximumWorld.Y,
                                        (corner & HIGH_Z) == 0 ? minimumWorld.Z : maximumWorld.Z};
        const float64 w = ProjectRow(matrix, W_ROW, pointWorld);
        if (w <= 0 || math::IsFinite(w) == false)
        {
            return false;
        }
        minimumW = corner == 0 ? w : math::Min(minimumW, w);
        const float64 x = ProjectRow(matrix, 0, pointWorld) / w;
        const float64 y = ProjectRow(matrix, 1, pointWorld) / w;
        if (math::IsFinite(x) == false || math::IsFinite(y) == false)
        {
            return false;
        }
        maximumX = math::Max(maximumX, math::Abs(x));
        maximumY = math::Max(maximumY, math::Abs(y));
    }
    const float64 scaleW = GetRowScale(matrix, W_ROW);
    const float64 width = (GetRowScale(matrix, 0) + maximumX * scaleW) * view.LodWidth;
    const float64 height = (GetRowScale(matrix, 1) + maximumY * scaleW) * view.LodHeight;
    outPixelsPerMetre = math::Max(width, height) * 0.5 / minimumW;
    return math::IsFinite(outPixelsPerMetre);
}

namespace
{
bool TryProjectError(const StaticCluster& node, const ViewDescription& view, float64& outPixels) noexcept
{
    float64 scale = 0;
    if (internal::TryGetPixelScale(node.MinimumWorld, node.MaximumWorld, view, scale) == false)
    {
        return false;
    }
    outPixels = scale * node.ErrorMetres;
    return math::IsFinite(outPixels);
}

struct Selection final
{
    const ViewDescription& View;
    float64 ErrorPixels;
    BorrowedView<const StaticCluster> Nodes;
    BorrowedView<const StaticClusterBinding> Bindings;
    BorrowedView<const uint8> Previous;
    BorrowedView<uint8> Candidate;
    BorrowedView<SceneItem> Items;
    StaticClusterReport& Report;

    [[nodiscard]] Status Select(usize index) noexcept
    {
        const StaticCluster& node = Nodes[index];
        const bool wasSplit = Previous.IsEmpty() == false && Previous[index] != 0;
        const float64 band = static_cast<float64>(View.LodHysteresis);
        const float64 threshold = ErrorPixels * (wasSplit == true ? 1 - band : 1 + band);
        float64 pixels = 0;
        const bool isCoarse = View.EnableLod == true && View.Reference == false && View.ShadowCasters == false &&
                              TryProjectError(node, View, pixels) == true && pixels <= threshold;
        if (isCoarse == true)
        {
            ++Report.Clusters;
            Report.ErrorPixels = math::Max(Report.ErrorPixels, pixels);
        }
        else
        {
            Candidate[index] = 1;
            if (node.IsLeaf() == false)
            {
                const Status left = Select(node.Left);
                return left == Status::Ready ? Select(node.Right) : left;
            }
            Report.Details += node.Count;
        }
        for (usize i = node.First; i < node.First + node.Count; ++i)
        {
            const StaticClusterBinding& binding = Bindings[i];
            const ClusterAssetState state = isCoarse == true ? binding.Coarse : binding.Detail;
            if (state != ClusterAssetState::Ready)
            {
                Report.BlockedSource = binding.Item.SourceId;
                Report.IsCoarseBlocked = isCoarse;
                return state == ClusterAssetState::Pending ? Status::NotReady : Status::Failed;
            }
            SceneItem& item = Items[i];
            item = binding.Item;
            if (isCoarse == true)
            {
                item.Geometry = item.LodGeometry;
            }
            item.LodGeometry = {};
            item.LodPixels = 0;
            item.PreviousLod = false;
        }
        return Status::Ready;
    }
};
} // namespace

foundation::usize StaticClusterView::GetStorageBytes() const noexcept
{
    return mItems.GetCapacity() * sizeof(SceneItem) + mPrevious.GetCapacity() + mCandidate.GetCapacity();
}

rhi::RasterStatus StaticClusterView::Publish(Renderer& inoutRenderer,
                                             const content::world_cells::StaticClusterTree& tree,
                                             foundation::BorrowedView<const StaticClusterBinding> bindings,
                                             const ViewDescription& view,
                                             foundation::float64 errorPixels,
                                             Snapshot& inoutSnapshot,
                                             StaticClusterReport& outReport,
                                             foundation::BorrowedView<const SceneItem> otherItems) noexcept
{
    outReport = {};
    if (otherItems.IsValid() == false || bindings.IsValid() == false ||
        bindings.GetSize() != tree.GetMembers().GetSize() || math::IsFinite(view.WorldToClip) == false ||
        math::IsFinite(errorPixels) == false || errorPixels <= 0 || math::IsFinite(view.LodHysteresis) == false ||
        view.LodHysteresis < 0 || view.LodHysteresis > 0.5F ||
        (view.EnableLod == true && (view.LodWidth == 0 || view.LodHeight == 0)))
    {
        return Status::InvalidDescription;
    }
    // Reject a degenerate projection before it can displace a drawable snapshot.
    math::Frustum frustum;
    const math::FrustumMode mode = view.InfiniteFar == true ? math::FrustumMode::InfiniteReverseZPerspective
                                                            : math::FrustumMode::FinitePerspectiveOrOrthographic;
    if ((view.InfiniteFar == true && view.Depth != DepthConvention::ReverseZ) ||
        math::TryExtractFrustum(view.WorldToClip, mode, frustum) != math::MathStatus::Success)
    {
        return Status::InvalidDescription;
    }
    for (usize i = 0; i < bindings.GetSize(); ++i)
    {
        if (bindings[i].Item.SourceId != tree.GetMembers()[i].Source.SourceId || bindings[i].Item.Pass != Layer::Opaque)
        {
            return Status::InvalidDescription;
        }
    }
    const usize count = tree.GetNodes().GetSize();
    mCandidate.Clear();
    if (mCandidate.TryResize(count, 0) == false || mItems.TryResize(bindings.GetSize()) == false)
    {
        return Status::OutOfMemory;
    }
    if (count != 0)
    {
        BorrowedView<const uint8> previous;
        if (tree.GetManifestDigest() == mManifest && count == mPrevious.GetSize())
        {
            previous = mPrevious;
        }
        Selection selection{view, errorPixels, tree.GetNodes(), bindings, previous, mCandidate, mItems, outReport};
        const Status selected = selection.Select(count - 1);
        if (selected != Status::Ready)
        {
            return selected;
        }
    }
    if (mItems.TryAddRange(otherItems) == false)
    {
        return Status::OutOfMemory;
    }
    const Status status = mHasSnapshot == true
                              ? inoutRenderer.ReplaceSnapshot(mItems.GetData(), mItems.GetSize(), inoutSnapshot)
                              : inoutRenderer.CreateSnapshot(mItems.GetData(), mItems.GetSize(), inoutSnapshot);
    if (status == Status::Ready)
    {
        mPrevious.Swap(mCandidate);
        mManifest = tree.GetManifestDigest();
        mHasSnapshot = true;
    }
    return status;
}
} // namespace ludus::graphics::renderer
