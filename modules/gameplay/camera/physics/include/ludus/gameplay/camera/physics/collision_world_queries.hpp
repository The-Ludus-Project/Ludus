#pragma once

/// @file
/// @brief Adapter that answers camera collision queries from a PhysicsCollision read view.
///
/// This is the only Ludus code that joins GameplayCamera and PhysicsCollision; the camera module itself links no
/// physics backend. See "C2 runtime and usage" in docs/architecture/camera-systems.md.

#include <ludus/foundation/base/core.h>

#include <ludus/gameplay/camera/collision.hpp>
#include <ludus/physics/collision/collision_world.h>

namespace ludus::gameplay::camera::physics
{
/// @brief CameraCollisionQueries over one active CollisionReadView.
///
/// Sweeps are closest sphere casts that report starting overlaps (CastConvexClosest with
/// InitialOverlapPolicy::Report); overlaps are Any-mode sphere overlaps. A collider's binding becomes the
/// blocker identity. World units are PhysicsCollision meters, so camera coordinates and distances inherit its
/// admitted envelope (MAX_COORDINATE_METERS, MAX_QUERY_DISTANCE_METERS). A rejected argument maps to
/// CameraQueryStatus::InvalidInput and every other backend failure (inactive view, stale query shape, a cast that
/// did not converge, an incomplete overlap answer) to Unavailable; outputs are then unchanged.
///
/// The adapter borrows the read view and the filter's ignored-collider view; both must stay alive and unchanged
/// while it is used. Construct one per update, after the colliders are posed for that presentation, and release
/// the read view after the camera solve. It never allocates and is used from the view's owner thread.
class CollisionWorldCameraQueries final : public CameraCollisionQueries
{
public:
    /// Bind an active read view.
    /// @param view Read view that answers every query; borrowed, must outlive this adapter.
    /// @param filter Colliders the camera may hit: exclude the followed bodies and any nonblocking material
    /// explicitly, for example with QueryFilter::IgnoredColliders or category bits.
    /// @param sceneRevision Game revision of the posed scene, copied into camera traces.
    CollisionWorldCameraQueries(const ludus::physics::collision::CollisionReadView& view,
                                const ludus::physics::collision::QueryFilter& filter,
                                foundation::uint64 sceneRevision) noexcept;

    /// The revision passed at construction.
    [[nodiscard]] foundation::uint64 GetSceneRevision() const noexcept override;

    /// Closest sphere cast with reported starting overlaps; see CameraCollisionQueries::TrySweepSphere.
    [[nodiscard]] CameraQueryStatus TrySweepSphere(const CameraSphereSweep& sweep,
                                                   CameraSweepResult& outResult) const noexcept override;

    /// Any-mode sphere overlap; see CameraCollisionQueries::TryOverlapSphere.
    [[nodiscard]] CameraQueryStatus TryOverlapSphere(const CameraSphereOverlap& overlap,
                                                     CameraOverlapResult& outResult) const noexcept override;

private:
    const ludus::physics::collision::CollisionReadView* mView;
    ludus::physics::collision::QueryFilter mFilter;
    foundation::uint64 mSceneRevision;
};
} // namespace ludus::gameplay::camera::physics
