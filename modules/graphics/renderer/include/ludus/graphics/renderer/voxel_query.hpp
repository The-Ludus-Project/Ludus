#pragma once

#include <ludus/content/voxel/voxel_raycast.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/scene_query_layout.h>

/// @file
/// Three-level LUVOX scene queries. See docs/architecture/voxel-worlds.md.
namespace ludus::graphics::renderer
{
/// A query scans at most this many grid boxes before descending into the intersected grids.
inline constexpr foundation::uint32 MAX_VOXEL_INSTANCES = 256;
/// Spatial axes of a voxel grid.
inline constexpr foundation::usize VOXEL_AXES = LUDUS_VOXEL_AXES;
/// Grid dimensions or coordinates in X, Y, Z order.
using VoxelCoordinates = foundation::StaticArray<foundation::uint32, VOXEL_AXES>;

/// Validated, owned LUVOX hierarchy shared by CPU picks and scene upload.
class VoxelAsset final
{
public:
    /// Validate and repack a borrowed LUVOX file, retaining no input pointers. On failure keep the old asset.
    [[nodiscard]] content::voxel::VoxelResult Load(foundation::BorrowedView<const foundation::uint8> bytes) noexcept;
    /// Cell counts, all zero before a successful Load.
    [[nodiscard]] LUDUS_INLINE VoxelCoordinates GetSize() const noexcept
    {
        return mSize;
    }
    /// Length of one cell in object metres, zero before a successful Load.
    [[nodiscard]] LUDUS_INLINE foundation::float64 GetCellSize() const noexcept
    {
        return mCellSize;
    }
    /// Packed chunk, block and cell words, borrowed until the next successful Load or destruction.
    [[nodiscard]] LUDUS_INLINE const foundation::Array<foundation::uint32>& GetNodes() const noexcept
    {
        return mNodes;
    }
    /// Palette indexed by material minus one, borrowed until the next successful Load or destruction.
    [[nodiscard]] LUDUS_INLINE const foundation::Array<content::voxel::VoxelMaterial>& GetPalette() const noexcept
    {
        return mPalette;
    }

private:
    VoxelCoordinates mSize{};
    foundation::float64 mCellSize = 0;
    foundation::Array<foundation::uint32> mNodes;
    foundation::Array<content::voxel::VoxelMaterial> mPalette;
};
/// One placed grid. The caller keeps the asset alive and unchanged throughout a query or scene update.
struct VoxelInstance final
{
    foundation::uint64 SourceId = 0;           ///< Stable nonzero World identity.
    foundation::math::Affine3 ObjectToWorld{}; ///< Invertible map from object metres to world metres.
    const VoxelAsset* AssetOrNull = nullptr;   ///< Required, successfully loaded grid.
};
/// One cell to ignore, identified by a prior hit in the same instance view.
struct VoxelCellReference final
{
    foundation::uint32 InstanceIndex = MAX_VOXEL_INSTANCES; ///< The default lies outside every legal view.
    foundation::uint32 PrimitiveIndex = 0;                  ///< X-fastest cell number within the instance.
};
/// Unit world ray over a closed interval in metres.
struct VoxelQueryRay final
{
    foundation::math::Vector3d OriginWorld{};     ///< Finite starting point.
    foundation::math::Vector3d DirectionWorld{};  ///< Unit vector.
    foundation::float64 MinimumDistanceWorld = 0; ///< Nonnegative near clip.
    foundation::float64 MaximumDistanceWorld = 0; ///< Inclusive far clip.
    VoxelCellReference FirstExcluded{};           ///< Optional first excluded cell.
    VoxelCellReference SecondExcluded{};          ///< Optional second excluded cell.
};
/// Nearest occupied cell and its reconstructed interaction.
struct VoxelInteraction final
{
    content::voxel::VoxelRayHit Hit{};          ///< Cell, entered face and palette index. Distance is in world metres.
    foundation::uint32 InstanceIndex = 0;       ///< Index in the supplied view.
    foundation::uint32 PrimitiveIndex = 0;      ///< X-fastest linear cell index in this instance.
    foundation::math::Vector3d PositionWorld{}; ///< Exact point on the ray in metres.
    foundation::math::Vector3d NormalWorld{};   ///< Outward unit normal, zero for a start inside.
};
/// Validate identity, asset and placement, returning inverse linear rows as columns on success only.
[[nodiscard]] bool TryGetVoxelNormalMatrix(const VoxelInstance& instance,
                                           foundation::math::Matrix3& outMatrix) noexcept;
/// Find the closest occupied cell, breaking ties by source then instance. The view is borrowed for this call.
/// Returns false on miss or invalid input and preserves outHit.
[[nodiscard]] bool TryTraceVoxels(foundation::BorrowedView<const VoxelInstance> instances,
                                  const VoxelQueryRay& ray,
                                  VoxelInteraction& outHit) noexcept;
/// Whether any occupied cell blocks this segment. Requires valid instances and ray, borrowed for this call.
[[nodiscard]] bool IsVoxelOccluded(foundation::BorrowedView<const VoxelInstance> instances,
                                   const VoxelQueryRay& ray) noexcept;
} // namespace ludus::graphics::renderer
