#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/skinning.hpp>
#include <ludus/graphics/rhi/ray.h>

namespace ludus::graphics::renderer
{
/// One local triangle list. Share its index across rigid instances. Give independently animated actors distinct IDs.
struct DynamicRayGeometry final
{
    foundation::uint64 Id = 0; ///< Stable nonzero identity across revisions, unique in this table.
    foundation::BorrowedView<const foundation::math::Vector3> PositionsMesh; ///< Bind positions in metres.
    foundation::BorrowedView<const foundation::uint32> Indices; ///< Original triangle order defines primitive IDs.
    /// Optional preweighted sum of morph displacements in bind metres, one per vertex, applied before skinning.
    foundation::BorrowedView<const foundation::math::Vector3> MorphDeltasMesh;
    foundation::BorrowedView<const SkinInfluence> Influences; ///< One per vertex or empty for unskinned geometry.
    foundation::BorrowedView<const foundation::math::Affine3> Palette; ///< Same palette as raster, empty iff rigid.
    bool IsMasked = false;      ///< Every triangle accepts the instance opacity test. Changing this rebuilds the BLAS.
    bool ShouldRebuild = false; ///< Force a fresh BLAS, for measurement or caller-observed traversal degradation.
};

/// One ray-visible placement. The order may change between generations.
struct DynamicRayInstance final
{
    foundation::uint64 SourceId = 0;          ///< Nonzero stable World identity, unique in this generation.
    foundation::usize GeometryIndex = 0;      ///< Index into the submitted geometry table.
    foundation::math::Affine3 MeshToWorld{};  ///< Finite nonsingular transform relative to RegionWorld.
    foundation::math::Vector3d RegionWorld{}; ///< Wide origin in metres, rebased before narrowing the translation.
    foundation::uint32 Mask = rhi::RayInstanceDescription{}.Mask; ///< Low eight visibility bits, nonzero.
    foundation::float32 Opacity = 1;                              ///< Scalar coverage in [0,1] for masked geometry.
    foundation::float32 AlphaCutoff = 0.5F;                       ///< Reject coverage below this value in [0,1].
};

/// Borrowed for Queue only. A complete snapshot, including off-camera ray casters.
struct DynamicRayFrame final
{
    foundation::uint64 Generation = 0; ///< Strictly increasing nonzero revision, including superseding requests.
    foundation::BorrowedView<const DynamicRayGeometry> Geometry;  ///< Only resident geometry used in this frame.
    foundation::BorrowedView<const DynamicRayInstance> Instances; ///< Empty with empty geometry clears the scene.
    foundation::math::Vector3d OriginWorld{}; ///< Subtract this from world ray origins too, in float64 metres.
    foundation::usize ByteBudget = 0;         ///< Device-wide ray resident plus pending scratch limit during builds.
    bool ShouldRebuild = false;               ///< Rebuild every BLAS and the TLAS, even for identical inputs.
};

/// Work performed to publish one immutable native query scene.
struct DynamicRayReport final
{
    foundation::uint64 Generation = 0;       ///< Zero until the first publication.
    foundation::usize Reused = 0;            ///< Distinct unchanged BLAS.
    foundation::usize Refitted = 0;          ///< New BLAS built from an update-enabled source.
    foundation::usize Built = 0;             ///< Fresh BLAS.
    bool IsSceneBuilt = false;               ///< Fresh TLAS. Both scene flags false indicate reuse.
    bool IsSceneRefitted = false;            ///< TLAS refitted with identical geometry incarnations.
    foundation::usize PeakResidentBytes = 0; ///< Device ray resources including old and new incarnations.
    foundation::usize PeakScratchBytes = 0;  ///< Peak concurrent native build scratch requirement.
    foundation::usize PeakTotalBytes = 0;    ///< Largest simultaneous sum, excluding driver overhead and host copies.
};

/// Transactional native inline queries. Construct, queue, poll, query and destroy on the device owner thread
/// between frames, before device shutdown. On loss discard this object and requeue on the new device.
/// No implicit software fallback. Devices without native updates rebuild changed structures.
class DynamicRayScene final
{
public:
    /// Borrows the device for this object's lifetime.
    explicit DynamicRayScene(rhi::DeviceHandle device) noexcept;
    /// Detaches both generations. Submitted RHI uses retain their exact resources.
    ~DynamicRayScene() noexcept;
    /// Begin a newer revision, superseding pending work. Pending requires Poll even for an unchanged scene.
    /// Stale requests return InvalidState without cancelling newer work. Errors preserve the published scene.
    [[nodiscard]] rhi::RasterStatus Queue(const DynamicRayFrame& frame) noexcept;
    /// Advance without waiting. Ready atomically publishes the new scene and IDs. Failure discards only
    /// the candidate. With no pending revision returns InvalidState.
    [[nodiscard]] rhi::RasterStatus Poll() noexcept;
    /// Borrow the last Ready handle until the next publication or destruction. Null before first publication.
    [[nodiscard]] rhi::RaySceneHandle GetScene() const noexcept;
    /// Return the accepted generation and its work counts, unchanged during pending or failed preparation.
    [[nodiscard]] DynamicRayReport GetReport() const noexcept;
    /// Resolve a closest hit against its submitted generation. Returns zero for stale or invalid indices.
    [[nodiscard]] foundation::uint64 GetSourceId(foundation::uint64 generation, foundation::usize index) const noexcept;

private:
    struct Revision;
    rhi::DeviceHandle mDevice;
    foundation::uint64 mLatest = 0;
    foundation::core::UniquePtr<Revision> mAccepted;
    foundation::core::UniquePtr<Revision> mPending;
};
} // namespace ludus::graphics::renderer
