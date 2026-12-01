#include <ludus/gameplay/camera/physics/collision_world_queries.hpp>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::gameplay::camera::physics
{
namespace collision = ludus::physics::collision;
using foundation::uint64;

namespace
{
[[nodiscard]] CameraQueryStatus ToQueryStatus(collision::Status status) noexcept
{
    switch (status)
    {
        case collision::Status::Success:
            return CameraQueryStatus::Success;
        case collision::Status::InvalidArgument:
        case collision::Status::NonFiniteInput:
        case collision::Status::OutOfRange:
            return CameraQueryStatus::InvalidInput;
        default:
            return CameraQueryStatus::Unavailable;
    }
}

[[nodiscard]] collision::ConvexShape MakeSphere(foundation::float64 radius) noexcept
{
    return { .Kind = collision::ConvexShapeKind::Sphere, .RadiusMeters = radius };
}
} // namespace

CollisionWorldCameraQueries::CollisionWorldCameraQueries(const collision::CollisionReadView& view,
                                                         const collision::QueryFilter& filter,
                                                         uint64 sceneRevision) noexcept
    : mView(&view), mFilter(filter), mSceneRevision(sceneRevision)
{
}

uint64 CollisionWorldCameraQueries::GetSceneRevision() const noexcept
{
    return mSceneRevision;
}

CameraQueryStatus CollisionWorldCameraQueries::TrySweepSphere(const CameraSphereSweep& sweep,
                                                              CameraSweepResult& outResult) const noexcept
{
    const collision::WorldConvexCastInput input
    {
        .Shape = MakeSphere(sweep.Radius),
        .PositionWorld = sweep.StartWorld,
        .TranslationWorld = sweep.TranslationWorld,
        .OverlapPolicy = collision::InitialOverlapPolicy::Report,
        .Filter = mFilter,
    };
    collision::WorldConvexCastResult cast;
    const CameraQueryStatus status = ToQueryStatus(mView->CastConvexClosest(input, cast));
    if (status != CameraQueryStatus::Success)
    {
        return status;
    }
    CameraSweepResult result;
    if (cast.HasHit == true)
    {
        result =
        {
            .Outcome =
                cast.HasStartedOverlapping == true ? CameraSweepOutcome::StartedOverlapping : CameraSweepOutcome::Hit,
            .Fraction = cast.HasStartedOverlapping == true ? 0.0 : cast.Fraction,
            .HasNormal = cast.HasNormal,
            .NormalWorld = cast.NormalWorld,
            .BlockerId = cast.Binding,
        };
    }
    outResult = result;
    return CameraQueryStatus::Success;
}

CameraQueryStatus CollisionWorldCameraQueries::TryOverlapSphere(const CameraSphereOverlap& overlap,
                                                                CameraOverlapResult& outResult) const noexcept
{
    const collision::WorldOverlapInput input
    {
        .Shape = MakeSphere(overlap.Radius),
        .PositionWorld = overlap.CenterWorld,
        .Mode = collision::OverlapMode::Any,
        .Filter = mFilter,
    };
    foundation::StaticArray<collision::ColliderOverlap, 1> records{};
    collision::WorldOverlapResult found;
    const CameraQueryStatus status = ToQueryStatus(
        mView->Overlap(input,
                       foundation::BorrowedView<collision::ColliderOverlap>(records.GetData(), records.GetSize()),
                       found));
    if (status != CameraQueryStatus::Success)
    {
        return status;
    }
    // An Any query with a one-record buffer should always complete. A truncated answer, or an overlap without its
    // record, is never trusted as clear (CameraCollisionQueries contract): report it unavailable instead.
    if (found.IsComplete == false || (found.HasOverlap == true && found.WrittenCount == 0))
    {
        return CameraQueryStatus::Unavailable;
    }
    outResult =
    {
        .IsOverlapping = found.HasOverlap,
        .BlockerId = found.HasOverlap == true ? records[0].Binding : 0,
    };
    return CameraQueryStatus::Success;
}
} // namespace ludus::gameplay::camera::physics
