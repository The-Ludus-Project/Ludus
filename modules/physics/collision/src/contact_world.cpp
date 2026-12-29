// Contact queries of a collision world: candidate pairs from the collider hierarchy and per-pair contact generation.

#include <ludus/physics/collision/collision_world.h>

#include "internal/collider_hierarchy.h"
#include "internal/contact_generation.h"
#include "internal/convex_cast.h"
#include "internal/convex_support.h"
#include "internal/query_validation.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/contacts.h>
#include <ludus/physics/collision/queries.h>
#include <ludus/physics/collision/status.h>

namespace ludus::physics::collision
{
namespace
{
namespace math = foundation::math;
using foundation::StaticArray;

Status ValidateOffset(float64 offsetMeters) noexcept
{
    if (math::IsFinite(offsetMeters) == false)
    {
        return Status::NonFiniteInput;
    }
    return offsetMeters >= 0.0 && offsetMeters <= MAX_CONTACT_OFFSET_METERS ? Status::Success : Status::OutOfRange;
}

Status ValidatePath(const SeparationInput& input) noexcept
{
    if (input.PathPosesWorld.IsValid() == false)
    {
        return Status::InvalidArgument;
    }
    if (math::IsFinite(input.PathDepthMeters) == false || math::IsFinite(input.PathTouchMeters) == false)
    {
        return Status::NonFiniteInput;
    }
    if (input.PathPosesWorld.GetSize() > MAX_SEPARATION_PATH_POSES || input.PathDepthMeters < 0.0 ||
        input.PathDepthMeters > MAX_QUERY_DISTANCE_METERS || input.PathTouchMeters < 0.0 ||
        input.PathTouchMeters > MAX_QUERY_DISTANCE_METERS)
    {
        return Status::OutOfRange;
    }
    for (const RigidPose& pose : input.PathPosesWorld)
    {
        const Status status = internal::ValidateRigidPose(pose);
        if (status != Status::Success)
        {
            return status;
        }
    }
    return Status::Success;
}

bool AreBoundsOverlapping(math::Vector3d firstMinimum,
                          math::Vector3d firstMaximum,
                          math::Vector3d secondMinimum,
                          math::Vector3d secondMaximum) noexcept
{
    return firstMinimum.X <= secondMaximum.X && firstMaximum.X >= secondMinimum.X &&
           firstMinimum.Y <= secondMaximum.Y && firstMaximum.Y >= secondMinimum.Y &&
           firstMinimum.Z <= secondMaximum.Z && firstMaximum.Z >= secondMinimum.Z;
}
} // namespace

/// Contact query implementation with access to collider slots.
class CollisionWorldContacts final
{
public:
    /// Candidates of `input.Collider` within `reachMeters`, already validated; input.MarginMeters is ignored.
    static Status FindCandidates(const CollisionWorld& world,
                                 const ContactCandidateInput& input,
                                 float64 reachMeters,
                                 foundation::BorrowedView<ColliderHandle> candidateBuffer,
                                 ContactCandidateResult& outResult,
                                 bool isSensorQuery = false) noexcept;
    static Status Generate(const CollisionWorld& world,
                           ColliderHandle first,
                           ColliderHandle second,
                           const ContactSettings& settings,
                           ContactPairContacts& outContacts) noexcept;
    static Status
    Separate(const CollisionWorld& world, const SeparationInput& input, SeparationResult& outResult) noexcept;

private:
    using Slot = CollisionWorld::Slot;

    /// A pair frame: world axes about an origin, or a mesh collider's local frame.
    struct Frame final
    {
        math::Vector3d Origin{};
        math::Vector3d AxisX{1.0, 0.0, 0.0};
        math::Vector3d AxisY{0.0, 1.0, 0.0};
        math::Vector3d AxisZ{0.0, 0.0, 1.0};
    };

    static math::Vector3d toFrameDirection(const Frame& frame, math::Vector3d directionWorld) noexcept
    {
        return {math::Dot(directionWorld, frame.AxisX),
                math::Dot(directionWorld, frame.AxisY),
                math::Dot(directionWorld, frame.AxisZ)};
    }

    static math::Vector3d toWorldDirection(const Frame& frame, math::Vector3d direction) noexcept
    {
        return frame.AxisX * direction.X + frame.AxisY * direction.Y + frame.AxisZ * direction.Z;
    }

    /// A convex collider's shape posed in a pair frame.
    static internal::ContactShape poseConvex(const Slot& slot, const Frame& frame) noexcept;
    /// A convex collider's shape posed in a pair frame at a world pose other than its own.
    static internal::ContactShape poseConvexAt(const Slot& slot,
                                               const internal::PosedConvex& rotationWorld,
                                               math::Vector3d positionWorld,
                                               const Frame& frame) noexcept;
    /// Reduce every patch and write it in world space; `isMirrored` swaps the two sides of the pair.
    static void publish(internal::PairAccumulator& inoutPair,
                        const Frame& frame,
                        bool isMirrored,
                        ContactPairContacts& outContacts) noexcept;
};

Status CollisionWorldContacts::FindCandidates(const CollisionWorld& world,
                                              const ContactCandidateInput& input,
                                              float64 reachMeters,
                                              foundation::BorrowedView<ColliderHandle> candidateBuffer,
                                              ContactCandidateResult& outResult,
                                              bool isSensorQuery) noexcept
{
    const Slot* subjectOrNull = world.findLive(input.Collider);
    if (subjectOrNull == nullptr)
    {
        return Status::InvalidHandle;
    }
    if ((input.Traversal != QueryTraversal::Hierarchy && input.Traversal != QueryTraversal::AllTriangles) ||
        candidateBuffer.IsValid() == false)
    {
        return Status::InvalidArgument;
    }
    const Slot& subject = *subjectOrNull;
    ContactCandidateResult result;
    const bool isSubjectEligible =
        isSensorQuery == true ? subject.Description.Participation.IsSensor : subject.Description.Participation.IsSolid;
    if (subject.Description.IsEnabled == false || isSubjectEligible == false)
    {
        outResult = result;
        return Status::Success;
    }
    const math::Vector3d widening{reachMeters, reachMeters, reachMeters};
    const math::Vector3d minimum = subject.BoundsMinWorld - widening;
    const math::Vector3d maximum = subject.BoundsMaxWorld + widening;
    // Node bounds are exact unions of their leaves' bounds, so pruning with the same comparison misses nothing.
    const auto canReach = [&](const math::Vector3d& nodeMinimum, const math::Vector3d& nodeMaximum) {
        return AreBoundsOverlapping(minimum, maximum, nodeMinimum, nodeMaximum);
    };
    const auto visitSlot = [&](uint32 slotIndex, HierarchyVisit& outVisit) -> Status {
        (void)outVisit;
        const Slot& other = world.mSlots[slotIndex];
        if (other.IsLive == false || slotIndex == input.Collider.Slot || other.Description.IsEnabled == false ||
            (other.Description.Participation.IsSolid == false &&
             (isSensorQuery == false || other.Description.Participation.IsSensor == false)) ||
            ShouldCollide(subject.Description.Filter, other.Description.Filter) == false ||
            AreBoundsOverlapping(minimum, maximum, other.BoundsMinWorld, other.BoundsMaxWorld) == false)
        {
            return Status::Success;
        }
        if (result.WrittenCount < candidateBuffer.GetSize())
        {
            candidateBuffer[result.WrittenCount++] =
            {
                .Owner = world.mOwner,
                .Slot = slotIndex,
                .Generation = other.Generation,
            };
        }
        ++result.CandidateCount;
        return Status::Success;
    };
    Status traversal = Status::Success;
    if (input.Traversal == QueryTraversal::AllTriangles)
    {
        for (uint32 slotIndex = 0; slotIndex < world.mSlots.GetSize() && traversal == Status::Success; ++slotIndex)
        {
            HierarchyVisit visit = HierarchyVisit::Continue;
            traversal = visitSlot(slotIndex, visit);
        }
    }
    else
    {
        traversal = ColliderHierarchy::Traverse(world, canReach, visitSlot);
    }
    if (traversal != Status::Success)
    {
        return traversal;
    }
    // The hierarchy finds candidates in tree order; report them in slot order.
    foundation::Sort(
        candidateBuffer.GetDataOrNull(),
        result.WrittenCount,
        [](const ColliderHandle& first, const ColliderHandle& second) { return first.Slot < second.Slot; });
    result.IsComplete = result.WrittenCount == result.CandidateCount;
    outResult = result;
    return Status::Success;
}

internal::ContactShape CollisionWorldContacts::poseConvex(const Slot& slot, const Frame& frame) noexcept
{
    internal::PosedConvex axes;
    axes.AxisXMesh = toFrameDirection(frame, slot.AxisXWorld);
    axes.AxisYMesh = toFrameDirection(frame, slot.AxisYWorld);
    axes.AxisZMesh = toFrameDirection(frame, slot.AxisZWorld);
    internal::ContactShape shape;
    shape.Convex = internal::PoseConvexShape(slot.Convex, axes);
    shape.Position = toFrameDirection(frame, slot.Description.Pose.PositionWorld - frame.Origin);
    return shape;
}

void CollisionWorldContacts::publish(internal::PairAccumulator& inoutPair,
                                     const Frame& frame,
                                     bool isMirrored,
                                     ContactPairContacts& outContacts) noexcept
{
    ContactPairContacts contacts;
    contacts.GeneratedPointCount = inoutPair.GeneratedPointCount;
    contacts.TriangleTestCount = inoutPair.TriangleTestCount;
    contacts.DiscardedPatchCount = inoutPair.DiscardedPatchCount;
    for (uint32 patchIndex = 0; patchIndex < inoutPair.PatchCount; ++patchIndex)
    {
        internal::PatchAccumulator& patch = inoutPair.Patches[patchIndex];
        patch.Count = internal::ReduceContactPoints(patch.Points.GetData(), patch.Count, patch.Normal, inoutPair.Scale);
        const math::Vector3d normalWorld = toWorldDirection(frame, patch.Normal);
        contacts.Patches[contacts.PatchCount++] =
        {
            .NormalWorld = isMirrored == true ? -normalWorld : normalWorld,
            .FirstPoint = contacts.PointCount,
            .PointCount = patch.Count,
            .IsApproximate = patch.IsApproximate,
        };
        contacts.ApproximatePatchCount += patch.IsApproximate == true ? 1U : 0U;
        for (uint32 pointIndex = 0; pointIndex < patch.Count; ++pointIndex)
        {
            const internal::ManifoldPoint& point = patch.Points[pointIndex];
            contacts.Points[contacts.PointCount++] =
            {
                .PositionWorld = frame.Origin + toWorldDirection(frame, point.Position),
                .SeparationMeters = point.Separation,
                .FirstFeature = isMirrored == true ? point.SecondFeature : point.FirstFeature,
                .SecondFeature = isMirrored == true ? point.FirstFeature : point.SecondFeature,
                .TriangleIndex = point.TriangleIndex,
            };
        }
    }
    outContacts = contacts;
}

Status CollisionWorldContacts::Generate(const CollisionWorld& world,
                                        ColliderHandle first,
                                        ColliderHandle second,
                                        const ContactSettings& settings,
                                        ContactPairContacts& outContacts) noexcept
{
    const Slot* firstOrNull = world.findLive(first);
    const Slot* secondOrNull = world.findLive(second);
    if (firstOrNull == nullptr || secondOrNull == nullptr)
    {
        return Status::InvalidHandle;
    }
    if (first.Slot == second.Slot)
    {
        return Status::InvalidArgument;
    }
    const Status offset = ValidateOffset(settings.ContactOffsetMeters);
    if (offset != Status::Success)
    {
        return offset;
    }
    const Slot& firstSlot = *firstOrNull;
    const Slot& secondSlot = *secondOrNull;
    if (firstSlot.MeshOrNull != nullptr && secondSlot.MeshOrNull != nullptr)
    {
        return Status::Unsupported;
    }
    internal::PairAccumulator pair;
    if (firstSlot.MeshOrNull != nullptr || secondSlot.MeshOrNull != nullptr)
    {
        // Mesh pairs run in the mesh's local frame, with the convex shape as the kernels' first shape.
        const bool isMeshFirst = firstSlot.MeshOrNull != nullptr;
        const Slot& meshSlot = isMeshFirst == true ? firstSlot : secondSlot;
        const Slot& convexSlot = isMeshFirst == true ? secondSlot : firstSlot;
        const Frame frame
        {
            .Origin = meshSlot.Description.Pose.PositionWorld,
            .AxisX = meshSlot.AxisXWorld,
            .AxisY = meshSlot.AxisYWorld,
            .AxisZ = meshSlot.AxisZWorld,
        };
        internal::CollectMeshContacts(*meshSlot.MeshOrNull,
                                      poseConvex(convexSlot, frame),
                                      settings.ContactOffsetMeters,
                                      pair);
        publish(pair, frame, isMeshFirst, outContacts);
        return Status::Success;
    }
    // Two convex colliders run in world axes about the first one, so the answer ignores where the pair sits.
    const Frame frame{ .Origin = firstSlot.Description.Pose.PositionWorld };
    const internal::ContactShape firstShape = poseConvex(firstSlot, frame);
    const internal::ContactShape secondShape = poseConvex(secondSlot, frame);
    internal::Penetration penetration;
    internal::FindPenetration(firstShape, secondShape, settings.ContactOffsetMeters, penetration);
    if (penetration.HasContact == true)
    {
        internal::Manifold manifold;
        internal::BuildManifold(firstShape, secondShape, penetration, settings.ContactOffsetMeters, false, manifold);
        internal::AddManifold(manifold, internal::GetPairScale(firstShape, secondShape), pair);
    }
    publish(pair, frame, false, outContacts);
    return Status::Success;
}

internal::ContactShape CollisionWorldContacts::poseConvexAt(const Slot& slot,
                                                            const internal::PosedConvex& rotationWorld,
                                                            math::Vector3d positionWorld,
                                                            const Frame& frame) noexcept
{
    internal::PosedConvex axes;
    axes.AxisXMesh = toFrameDirection(frame, rotationWorld.AxisXMesh);
    axes.AxisYMesh = toFrameDirection(frame, rotationWorld.AxisYMesh);
    axes.AxisZMesh = toFrameDirection(frame, rotationWorld.AxisZMesh);
    internal::ContactShape shape;
    shape.Convex = internal::PoseConvexShape(slot.Convex, axes);
    shape.Position = toFrameDirection(frame, positionWorld - frame.Origin);
    return shape;
}

Status CollisionWorldContacts::Separate(const CollisionWorld& world,
                                        const SeparationInput& input,
                                        SeparationResult& outResult) noexcept
{
    const Slot* movingOrNull = world.findLive(input.Moving);
    const Slot* otherOrNull = world.findLive(input.Other);
    if (movingOrNull == nullptr || otherOrNull == nullptr)
    {
        return Status::InvalidHandle;
    }
    if (input.Moving.Slot == input.Other.Slot)
    {
        return Status::InvalidArgument;
    }
    const Status pose = internal::ValidateRigidPose(input.MovingPoseWorld);
    if (pose != Status::Success)
    {
        return pose;
    }
    if (math::IsFinite(input.MaxDistanceMeters) == false)
    {
        return Status::NonFiniteInput;
    }
    if (input.MaxDistanceMeters < 0.0 || input.MaxDistanceMeters > MAX_QUERY_DISTANCE_METERS)
    {
        return Status::OutOfRange;
    }
    const Status path = ValidatePath(input);
    if (path != Status::Success)
    {
        return path;
    }
    const Slot& moving = *movingOrNull;
    const Slot& other = *otherOrNull;
    if (moving.MeshOrNull != nullptr)
    {
        return Status::Unsupported;
    }
    internal::PosedConvex rotation;
    const bool isRotated = internal::TrySetRotation(input.MovingPoseWorld.OrientationWorld, rotation);
    LUDUS_ASSERT(isRotated == true);
    (void)isRotated;
    // Measure in the other collider's frame: a mesh's local frame, or world axes about a convex collider.
    const Frame frame
    {
        .Origin = other.Description.Pose.PositionWorld,
        .AxisX = other.MeshOrNull != nullptr ? other.AxisXWorld : math::Vector3d{1.0, 0.0, 0.0},
        .AxisY = other.MeshOrNull != nullptr ? other.AxisYWorld : math::Vector3d{0.0, 1.0, 0.0},
        .AxisZ = other.MeshOrNull != nullptr ? other.AxisZWorld : math::Vector3d{0.0, 0.0, 1.0},
    };
    const internal::ContactShape movingShape =
        poseConvexAt(moving, rotation, input.MovingPoseWorld.PositionWorld, frame);
    internal::Penetration closest;
    SeparationResult result{ .SeparationMeters = input.MaxDistanceMeters };
    float64 movingMargin = internal::GetContactMargin(movingShape);
    float64 otherMargin = 0.0;
    if (other.MeshOrNull != nullptr)
    {
        internal::MeshSeparation separation;
        StaticArray<internal::ContactShape, MAX_SEPARATION_PATH_POSES> pathShapes;
        const usize pathCount = input.PathPosesWorld.GetSize();
        for (usize index = 0; index < pathCount; ++index)
        {
            const RigidPose& pathPose = input.PathPosesWorld[index];
            internal::PosedConvex pathRotation;
            const bool isPathRotated = internal::TrySetRotation(pathPose.OrientationWorld, pathRotation);
            LUDUS_ASSERT(isPathRotated == true);
            (void)isPathRotated;
            pathShapes[index] = poseConvexAt(moving, pathRotation, pathPose.PositionWorld, frame);
        }
        internal::FindMeshSeparation(
            *other.MeshOrNull,
            movingShape,
            {
                .Poses = foundation::BorrowedView<const internal::ContactShape>(pathShapes.GetData(), pathCount),
                .Depth = input.PathDepthMeters,
                .Touch = input.PathTouchMeters,
            },
            input.MaxDistanceMeters,
            separation);
        result.IsWithinReach = separation.IsWithinReach;
        result.TriangleIndex = separation.TriangleIndex;
        result.HasTouchedTriangle = separation.HasTouchedTriangle;
        // The kernels measure from the convex shape toward the triangle: flip toward the moving collider.
        closest = separation.Closest;
        closest.Normal = -closest.Normal;
        const math::Vector3d swap = closest.FirstPoint;
        closest.FirstPoint = closest.SecondPoint;
        closest.SecondPoint = swap;
    }
    else
    {
        const internal::ContactShape otherShape = poseConvex(other, frame);
        otherMargin = internal::GetContactMargin(otherShape);
        internal::FindPenetration(otherShape, movingShape, input.MaxDistanceMeters, closest);
        result.IsWithinReach = closest.HasContact;
    }
    if (result.IsWithinReach == true)
    {
        // FirstPoint is on the other core and SecondPoint on the moving one; their surfaces are a margin outward.
        const math::Vector3d otherSurface = closest.FirstPoint + closest.Normal * otherMargin;
        const math::Vector3d movingSurface = closest.SecondPoint - closest.Normal * movingMargin;
        result.SeparationMeters = closest.Separation;
        result.NormalWorld = toWorldDirection(frame, closest.Normal);
        result.PositionWorld = frame.Origin + toWorldDirection(frame, (otherSurface + movingSurface) * 0.5);
    }
    outResult = result;
    return Status::Success;
}

Status CollisionReadView::FindSweepCandidates(const SweepCandidateInput& input,
                                              foundation::BorrowedView<ColliderHandle> candidateBuffer,
                                              ContactCandidateResult& outResult) const noexcept
{
    if (mWorldOrNull == nullptr)
    {
        return Status::InvalidPhase;
    }
    if (math::IsFinite(input.ReachMeters) == false)
    {
        return Status::NonFiniteInput;
    }
    if (input.ReachMeters < 0.0 || input.ReachMeters > MAX_QUERY_DISTANCE_METERS)
    {
        return Status::OutOfRange;
    }
    return CollisionWorldContacts::FindCandidates(*mWorldOrNull,
                                                  { .Collider = input.Collider, .Traversal = input.Traversal },
                                                  input.ReachMeters,
                                                  candidateBuffer,
                                                  outResult);
}

Status CollisionReadView::MeasureSeparation(const SeparationInput& input, SeparationResult& outResult) const noexcept
{
    if (mWorldOrNull == nullptr)
    {
        return Status::InvalidPhase;
    }
    return CollisionWorldContacts::Separate(*mWorldOrNull, input, outResult);
}

Status CollisionReadView::FindContactCandidates(const ContactCandidateInput& input,
                                                foundation::BorrowedView<ColliderHandle> candidateBuffer,
                                                ContactCandidateResult& outResult) const noexcept
{
    if (mWorldOrNull == nullptr)
    {
        return Status::InvalidPhase;
    }
    // Validate the handle first, as before the reach was shared with sweeps.
    if (mWorldOrNull->findLive(input.Collider) == nullptr)
    {
        return Status::InvalidHandle;
    }
    const Status margin = ValidateOffset(input.MarginMeters);
    if (margin != Status::Success)
    {
        return margin;
    }
    return CollisionWorldContacts::FindCandidates(*mWorldOrNull, input, input.MarginMeters, candidateBuffer, outResult);
}

Status CollisionReadView::FindSensorCandidates(ColliderHandle sensor,
                                               foundation::BorrowedView<ColliderHandle> candidateBuffer,
                                               ContactCandidateResult& outResult) const noexcept
{
    if (mWorldOrNull == nullptr)
    {
        return Status::InvalidPhase;
    }
    return CollisionWorldContacts::FindCandidates(*mWorldOrNull,
                                                  { .Collider = sensor },
                                                  0,
                                                  candidateBuffer,
                                                  outResult,
                                                  true);
}

Status CollisionReadView::GenerateContacts(ColliderHandle first,
                                           ColliderHandle second,
                                           const ContactSettings& settings,
                                           ContactPairContacts& outContacts) const noexcept
{
    if (mWorldOrNull == nullptr)
    {
        return Status::InvalidPhase;
    }
    return CollisionWorldContacts::Generate(*mWorldOrNull, first, second, settings, outContacts);
}
} // namespace ludus::physics::collision
