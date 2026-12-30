#include <ludus/gameplay/traversal/walking_controller.h>

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/sorted_map.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/physics/collision/queries.h>
#include <ludus/physics/collision/status.h>

// The editor's original walking preview was the first consumer of PhysicsCollision's closest box cast.
// See the sweep attribution beside CastTriangle in triangle_mesh_box_cast.cpp.

namespace ludus::gameplay::traversal
{
using namespace foundation;
namespace collision = physics::collision;
namespace math = foundation::math;

namespace
{
constexpr usize TRIANGLE_CORNER_COUNT = 3;
/// The cook source addresses world-space vertices with uint32 indices.
constexpr usize MAX_COLLISION_VERTICES = 0xFFFFFFFFU;
constexpr float64 STEP_HEIGHT_METRES = 0.35;
constexpr float64 GROUND_SNAP_METRES = 0.09;
constexpr float64 CONTACT_SKIN_METRES = 0.002;
constexpr float64 MAX_ASSISTED_RISE_METRES = 1.1;
constexpr float64 MAX_ASSISTED_REACH_METRES = 1.25;
// Cross above the authored surface so the descent can distinguish a raised obstruction from the lift/traverse.
constexpr float64 ASSISTED_TRAVERSE_CLEARANCE_METRES = 0.04;
constexpr float64 ASSISTED_LANDING_TOLERANCE_METRES = 2 * CONTACT_SKIN_METRES;
// A riser and its tread meet the falling box at one landing time, but their
// separating axes are scaled by different triangle areas, so the two fractions
// can differ by rounding.
constexpr float64 CONTACT_FRACTION_TOLERANCE = 1e-12;
constexpr float64 MIN_WALKABLE_NORMAL_Y = 0.7071067811865475;
constexpr float64 GRAVITY_METRES_PER_SECOND_SQUARED = WalkingJumpSettings::GRAVITY_METRES_PER_SECOND_SQUARED;
constexpr float64 FALL_LIMIT_BELOW_WORLD_METRES = 5;
constexpr float64 TICKS_PER_SECOND = 120;
constexpr float64 TICK_SECONDS = 1 / TICKS_PER_SECOND;
// Absorbs rounding in a grace interval that is a whole number of ticks, such as 0.1 s, before rounding down.
constexpr float64 GRACE_TICK_TOLERANCE = 1e-9;
constexpr float64 MAX_ELAPSED_SECONDS = 0.1;
constexpr uint32 MAX_SLIDE_CONTACTS = 3;

math::Vector3d ComputeHalfExtent(const WalkingBodyDimensions& dimensions) noexcept
{
    return {dimensions.HalfWidthMetres, dimensions.HeightMetres * 0.5, dimensions.HalfWidthMetres};
}

math::Vector3d ComputeCenterToEye(const WalkingBodyDimensions& dimensions) noexcept
{
    return {0, dimensions.EyeHeightMetres - dimensions.HeightMetres * 0.5, 0};
}

bool AreBodyDimensionsValid(const WalkingBodyDimensions& dimensions) noexcept
{
    const math::Vector3d halfExtentMetres = ComputeHalfExtent(dimensions);
    return halfExtentMetres.X > 0 && halfExtentMetres.X <= collision::MAX_QUERY_DISTANCE_METERS &&
           halfExtentMetres.Y > 0 && halfExtentMetres.Y <= collision::MAX_QUERY_DISTANCE_METERS &&
           dimensions.EyeHeightMetres > 0 && dimensions.EyeHeightMetres <= dimensions.HeightMetres;
}

bool AreDimensionsValid(const WalkingDimensions& dimensions) noexcept
{
    return AreBodyDimensionsValid(dimensions.Standing) == true && AreBodyDimensionsValid(dimensions.Crouched) == true &&
           dimensions.Crouched.HeightMetres <= dimensions.Standing.HeightMetres &&
           dimensions.Crouched.EyeHeightMetres <= dimensions.Standing.EyeHeightMetres &&
           dimensions.Crouched.HalfWidthMetres <= dimensions.Standing.HalfWidthMetres;
}

bool AreJumpSettingsValid(const WalkingJumpSettings& jump) noexcept
{
    return math::IsFinite(jump.TakeoffSpeedMetresPerSecond) == true && jump.TakeoffSpeedMetresPerSecond >= 0 &&
           jump.TakeoffSpeedMetresPerSecond <= WalkingJumpSettings::MAX_TAKEOFF_SPEED_METRES_PER_SECOND &&
           math::IsFinite(jump.LedgeGraceSeconds) == true && jump.LedgeGraceSeconds >= 0 &&
           jump.LedgeGraceSeconds <= WalkingJumpSettings::MAX_LEDGE_GRACE_SECONDS;
}

math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

bool TryNormalize(math::Vector3d directionWorld, math::Vector3d& outUnitWorld) noexcept
{
    const float64 length = math::Length(directionWorld);
    if (length <= 0 || math::IsFinite(length) == false)
    {
        return false;
    }
    outUnitWorld = directionWorld * (1 / length);
    return true;
}

float64 ComputeSafeFraction(math::Vector3d movementWorld, float64 fraction) noexcept
{
    const float64 length = math::Length(movementWorld);
    return length > CONTACT_SKIN_METRES ? math::Max(0.0, fraction - CONTACT_SKIN_METRES / length) : 0;
}

/// Whether a box centre lies inside the coordinate envelope PhysicsCollision queries admit.
bool IsWithinQueryEnvelope(math::Vector3d centerWorld) noexcept
{
    constexpr float64 LIMIT = static_cast<float64>(collision::MAX_COORDINATE_METERS);
    return math::Abs(centerWorld.X) <= LIMIT && math::Abs(centerWorld.Y) <= LIMIT && math::Abs(centerWorld.Z) <= LIMIT;
}

/// Whether a face can carry the player, by the same 45 degree limit as the contact normal.
bool IsSupportFace(math::Vector3 firstWorld, math::Vector3 secondWorld, math::Vector3 thirdWorld) noexcept
{
    const math::Vector3d faceWorld =
        math::Cross(Widen(secondWorld) - Widen(firstWorld), Widen(thirdWorld) - Widen(firstWorld));
    math::Vector3d unitWorld;
    return TryNormalize(faceWorld, unitWorld) == true && math::Abs(unitWorld.Y) >= MIN_WALKABLE_NORMAL_Y;
}

math::Vector3d RotateVector(math::Quaternion rotation, math::Vector3d vector) noexcept
{
    const float64 x = static_cast<float64>(rotation.X);
    const float64 y = static_cast<float64>(rotation.Y);
    const float64 z = static_cast<float64>(rotation.Z);
    const float64 w = static_cast<float64>(rotation.W);
    const math::Vector3d axis{x, y, z};
    const math::Vector3d doubledCross = math::Cross(axis, vector) * 2.0;
    return vector + doubledCross * w + math::Cross(axis, doubledCross);
}

bool TryNormalizeGroupPose(const ColliderGroupPose& pose,
                           ColliderGroupPose& outPose,
                           math::Quaternion& outInverseRotation) noexcept
{
    if (math::IsFinite(pose.TranslationWorld) == false || math::IsFinite(pose.Rotation) == false)
    {
        return false;
    }
    const float64 x = static_cast<float64>(pose.Rotation.X);
    const float64 y = static_cast<float64>(pose.Rotation.Y);
    const float64 z = static_cast<float64>(pose.Rotation.Z);
    const float64 w = static_cast<float64>(pose.Rotation.W);
    const float64 normSquared = x * x + y * y + z * z + w * w;
    if (math::IsFinite(normSquared) == false ||
        math::Abs(normSquared - 1.0) > collision::UNIT_QUATERNION_SQUARED_TOLERANCE)
    {
        return false;
    }
    const float64 inverseLength = 1.0 / math::Sqrt(normSquared);
    const math::Quaternion unitRotation{static_cast<float32>(x * inverseLength),
                                        static_cast<float32>(y * inverseLength),
                                        static_cast<float32>(z * inverseLength),
                                        static_cast<float32>(w * inverseLength)};
    outPose.TranslationWorld = pose.TranslationWorld;
    outPose.Rotation = unitRotation;
    outInverseRotation = math::Conjugate(unitRotation);
    return true;
}

bool HasGroupRotation(math::Quaternion rotation) noexcept
{
    return rotation.X != 0 || rotation.Y != 0 || rotation.Z != 0;
}

bool HasNonIdentityGroupPose(const ColliderGroupPose& pose) noexcept
{
    return pose.TranslationWorld.X != 0 || pose.TranslationWorld.Y != 0 || pose.TranslationWorld.Z != 0 ||
           HasGroupRotation(pose.Rotation) == true;
}

float64 ComputeTransformedMinY(const math::Aabb3& bounds, const ColliderGroupPose& pose) noexcept
{
    const math::Vector3d corners[]{
        {static_cast<float64>(bounds.Min.X), static_cast<float64>(bounds.Min.Y), static_cast<float64>(bounds.Min.Z)},
        {static_cast<float64>(bounds.Max.X), static_cast<float64>(bounds.Min.Y), static_cast<float64>(bounds.Min.Z)},
        {static_cast<float64>(bounds.Min.X), static_cast<float64>(bounds.Max.Y), static_cast<float64>(bounds.Min.Z)},
        {static_cast<float64>(bounds.Max.X), static_cast<float64>(bounds.Max.Y), static_cast<float64>(bounds.Min.Z)},
        {static_cast<float64>(bounds.Min.X), static_cast<float64>(bounds.Min.Y), static_cast<float64>(bounds.Max.Z)},
        {static_cast<float64>(bounds.Max.X), static_cast<float64>(bounds.Min.Y), static_cast<float64>(bounds.Max.Z)},
        {static_cast<float64>(bounds.Min.X), static_cast<float64>(bounds.Max.Y), static_cast<float64>(bounds.Max.Z)},
        {static_cast<float64>(bounds.Max.X), static_cast<float64>(bounds.Max.Y), static_cast<float64>(bounds.Max.Z)},
    };
    float64 lowestWorldY = static_cast<float64>(collision::MAX_COORDINATE_METERS);
    for (const math::Vector3d corner : corners)
    {
        const math::Vector3d posed = pose.TranslationWorld + RotateVector(pose.Rotation, corner);
        lowestWorldY = math::Min(lowestWorldY, posed.Y);
    }
    return lowestWorldY;
}

/// Cook one partition. An empty or entirely degenerate partition stays uncooked.
WalkingController::StartStatus CookPartition(BorrowedView<const math::Vector3> positionsWorld,
                                             BorrowedView<const uint32> indices,
                                             collision::TriangleMesh& outMesh) noexcept
{
    using StartStatus = WalkingController::StartStatus;
    if (indices.GetSize() == 0)
    {
        return StartStatus::Ready;
    }
    // Leave degenerate triangles out instead of failing the walk, as the preview always has:
    // imported meshes often carry zero-area slivers. The walk uses casts only, which do not read
    // the edge classification that contact generation needs, so the cook skips it.
    constexpr collision::TriangleMeshCookSettings SETTINGS
    {
        .DegeneratePolicy = collision::DegenerateTrianglePolicy::Skip,
        .EdgePolicy = collision::InternalEdgePolicy::KeepAll,
    };
    const collision::TriangleMeshSource source{ .PositionsMesh = positionsWorld, .Indices = indices };
    switch (collision::TriangleMesh::TryCook(source, SETTINGS, outMesh).Result)
    {
        case collision::Status::Success:
        case collision::Status::NoGeometry:
            return StartStatus::Ready;
        case collision::Status::CapacityExceeded:
            return StartStatus::GeometryTooLarge;
        case collision::Status::OutOfRange:
            return StartStatus::GeometryOutOfRange;
        default:
            return StartStatus::GeometryUnavailable;
    }
}
} // namespace

math::Aabb3 WalkingController::ComputeBodyBounds(math::Vector3d eyeWorld,
                                                 const WalkingBodyDimensions& dimensions) noexcept
{
    const math::Vector3d centerWorld = eyeWorld - ComputeCenterToEye(dimensions);
    const math::Vector3d halfExtentMetres = ComputeHalfExtent(dimensions);
    const math::Vector3d minimumWorld = centerWorld - halfExtentMetres;
    const math::Vector3d maximumWorld = centerWorld + halfExtentMetres;
    return {{static_cast<float32>(minimumWorld.X),
             static_cast<float32>(minimumWorld.Y),
             static_cast<float32>(minimumWorld.Z)},
            {static_cast<float32>(maximumWorld.X),
             static_cast<float32>(maximumWorld.Y),
             static_cast<float32>(maximumWorld.Z)}};
}

WalkingController::StartStatus WalkingController::Start(BorrowedView<const StaticColliderInstance> instances,
                                                        math::Vector3d eyeWorld,
                                                        const WalkingDimensions& dimensions,
                                                        const WalkingJumpSettings& jump) noexcept
{
    WalkingController candidate;
    const StartStatus cooked = candidate.Cook(instances, dimensions, jump);
    if (cooked != StartStatus::Ready)
    {
        return cooked;
    }
    const StartStatus placed = candidate.Place(eyeWorld);
    if (placed != StartStatus::Ready)
    {
        return placed;
    }
    *this = Move(candidate);
    return StartStatus::Ready;
}

WalkingController::StartStatus WalkingController::Cook(BorrowedView<const StaticColliderInstance> instances,
                                                       const WalkingDimensions& dimensions,
                                                       const WalkingJumpSettings& jump) noexcept
{
    if (AreDimensionsValid(dimensions) == false)
    {
        return StartStatus::InvalidDimensions;
    }
    if (AreJumpSettingsValid(jump) == false)
    {
        return StartStatus::InvalidJumpSettings;
    }
    WalkingController candidate;
    candidate.mDimensions = dimensions;
    candidate.mJump = jump;
    candidate.mLedgeGraceTicks =
        static_cast<uint32>(math::Floor(jump.LedgeGraceSeconds * TICKS_PER_SECOND + GRACE_TICK_TOLERANCE));
    const StartStatus built = candidate.build(instances);
    if (built != StartStatus::Ready)
    {
        return built;
    }
    if (candidate.hasGeometry() == false)
    {
        return StartStatus::NoGeometry;
    }
    *this = Move(candidate);
    return StartStatus::Ready;
}

WalkingController::StartStatus
WalkingController::ReplaceStaticGeometry(BorrowedView<const StaticColliderInstance> instances) noexcept
{
    const StartStatus staged = StageStaticGeometry(instances);
    if (staged == StartStatus::Ready)
    {
        PublishStaticGeometry();
    }
    return staged;
}

WalkingController::StartStatus
WalkingController::StageStaticGeometry(BorrowedView<const StaticColliderInstance> instances) noexcept
{
    if (mIsPlaced == false || instances.IsValid() == false)
    {
        return StartStatus::GeometryUnavailable;
    }
    for (const ColliderSet& set : mColliders)
    {
        if (set.Group != 0)
        {
            return StartStatus::GeometryUnavailable;
        }
    }
    for (const StaticColliderInstance& instance : instances)
    {
        if (instance.Group != 0)
        {
            return StartStatus::GeometryUnavailable;
        }
    }
    WalkingController candidate;
    const StartStatus built = candidate.build(instances);
    if (built != StartStatus::Ready && built != StartStatus::NoGeometry)
    {
        return built;
    }
    if (candidate.castBody(mCenterWorld, {}, ComputeHalfExtent(getBodyDimensions())).IsPenetrating == true ||
        candidate.isInsideVoxelGrid(mCenterWorld) == true ||
        candidate.castBody(mSpawnCenterWorld, {}, ComputeHalfExtent(mDimensions.Standing)).IsPenetrating == true ||
        candidate.isInsideVoxelGrid(mSpawnCenterWorld) == true)
    {
        return StartStatus::SpawnObstructed;
    }
    // build always makes a permanent set, even when the last triangle was removed.
    mStagedColliders = Move(candidate.mColliders);
    return StartStatus::Ready;
}

void WalkingController::PublishStaticGeometry() noexcept
{
    if (mStagedColliders.IsEmpty() == true)
    {
        return;
    }
    mColliders = Move(mStagedColliders);
    refreshLowestWorldY();
    if (hasGeometry() == false)
    {
        mLowestWorldY = mCenterWorld.Y;
    }
    mIsGrounded = mVerticalSpeed <= 0 && cast(mCenterWorld, {0, -GROUND_SNAP_METRES, 0}).IsWalkable == true;
}

// An overlap cast alone cannot see a body entirely surrounded by filled cells. Across all sections of
// each solid, the first crossing from an interior point faces away. Internal chunk faces are absent.
bool WalkingController::isInsideVoxelGrid(math::Vector3d centerWorld) const noexcept
{
    const collision::RaycastInput ray
    {
        .OriginMesh = centerWorld,
        .DirectionMesh = {0, 1, 0},
        .MaxDistanceMeters = collision::MAX_QUERY_DISTANCE_METERS,
    };
    using Crossings = SortedMap<uint32, collision::RaycastResult>;
    Crossings crossings;
    for (const ColliderSet& set : mColliders)
    {
        if (set.VoxelGrid == 0)
        {
            continue;
        }
        collision::RaycastResult* closestOrNull = crossings.TryAddInPlace(set.VoxelGrid).Value;
        if (closestOrNull == nullptr)
        {
            return true;
        }
        for (const collision::TriangleMesh* mesh : {&set.Support, &set.Obstacle})
        {
            collision::RaycastResult hit;
            if (mesh->IsCooked() == true && mesh->RaycastClosest(ray, hit) != collision::Status::Success)
            {
                return true;
            }
            if (hit.HasHit == true &&
                (closestOrNull->HasHit == false || hit.DistanceMeters < closestOrNull->DistanceMeters))
            {
                *closestOrNull = hit;
            }
        }
    }
    for (const Crossings::Entry& crossing : crossings)
    {
        if (crossing.Value.HasHit == true && crossing.Value.IsFrontFace == false)
        {
            return true;
        }
    }
    return false;
}

WalkingController::StartStatus WalkingController::Place(math::Vector3d eyeWorld) noexcept
{
    if (hasGeometry() == false)
    {
        return StartStatus::NoGeometry;
    }
    if (math::IsFinite(eyeWorld) == false)
    {
        return StartStatus::SpawnObstructed;
    }
    const math::Vector3d centerWorld = eyeWorld - ComputeCenterToEye(mDimensions.Standing);
    if (IsWithinQueryEnvelope(centerWorld) == false)
    {
        return StartStatus::SpawnOutOfRange;
    }
    if (castBody(centerWorld, {}, ComputeHalfExtent(mDimensions.Standing)).IsPenetrating == true ||
        isInsideVoxelGrid(centerWorld) == true)
    {
        return StartStatus::SpawnObstructed;
    }
    mCenterWorld = centerWorld;
    mSpawnCenterWorld = centerWorld;
    mVerticalSpeed = 0;
    mPendingTicks = 0;
    mStance = WalkingStance::Standing;
    mLastStanceRequest = StanceRequest::None;
    mPendingStanceRequest = StanceRequest::None;
    mHasPendingAssistedStep = false;
    mHasPendingLanding = false;
    mWasAssistedStepHeld = false;
    mShouldJump = false;
    mWasJumpHeld = false;
    mIsPlaced = true;
    mIsGrounded = cast(mCenterWorld, {0, -GROUND_SNAP_METRES, 0}).IsWalkable;
    mHasLedgeGrace = mIsGrounded;
    mUnsupportedTicks = 0;
    return StartStatus::Ready;
}

bool WalkingController::FindFloorBelow(float64& outDropMetres) const noexcept
{
    // Fall to where the body's base reaches the lowest collider point, as far as a fall can land on anything.
    const float64 fallMetres =
        mCenterWorld.Y - ComputeHalfExtent(getBodyDimensions()).Y - mLowestWorldY + GROUND_SNAP_METRES;
    if (mIsPlaced == false || fallMetres <= 0 || math::IsFinite(fallMetres) == false)
    {
        return false;
    }
    const math::Vector3d fallWorld{0, -fallMetres, 0};
    const Hit hit = cast(mCenterWorld, fallWorld);
    if (hit.HasContact == false || hit.IsWalkable == false || hit.IsPenetrating == true)
    {
        return false;
    }
    outDropMetres = fallMetres * ComputeSafeFraction(fallWorld, hit.Fraction);
    return true;
}

void WalkingController::Reset() noexcept
{
    *this = {};
}

WalkingController::StartStatus WalkingController::build(BorrowedView<const StaticColliderInstance> instances) noexcept
{
    if (instances.IsValid() == false)
    {
        return StartStatus::GeometryUnavailable;
    }
    usize triangleCount = 0;
    constexpr usize MAX_TRIANGLES = collision::MAX_TRIANGLE_MESH_TRIANGLES;
    if (mColliders.TryAdd({}) == false)
    {
        return StartStatus::GeometryUnavailable;
    }
    for (const StaticColliderInstance& instance : instances)
    {
        const usize count = instance.TriangleIndices.GetSize();
        if (instance.PositionsMesh.IsValid() == false || instance.TriangleIndices.IsValid() == false ||
            count % TRIANGLE_CORNER_COUNT != 0)
        {
            return StartStatus::GeometryUnavailable;
        }
        if (count / TRIANGLE_CORNER_COUNT > MAX_TRIANGLES - triangleCount)
        {
            return StartStatus::GeometryTooLarge;
        }
        triangleCount += count / TRIANGLE_CORNER_COUNT;
        if (instance.VoxelGrid != 0)
        {
            if (instance.Group != 0)
            {
                return StartStatus::GeometryUnavailable;
            }
            continue;
        }
        bool isKnownGroup = false;
        for (const ColliderSet& set : mColliders)
        {
            isKnownGroup = isKnownGroup == true || set.Group == instance.Group;
        }
        if (isKnownGroup == false)
        {
            ColliderSet group;
            group.Group = instance.Group;
            if (mColliders.TryAdd(Move(group)) == false)
            {
                return StartStatus::GeometryUnavailable;
            }
        }
    }
    if (triangleCount == 0)
    {
        return StartStatus::NoGeometry;
    }
    for (ColliderSet& set : mColliders)
    {
        const StartStatus cooked = cookSet(instances, set);
        if (cooked != StartStatus::Ready)
        {
            return cooked;
        }
    }
    for (const StaticColliderInstance& instance : instances)
    {
        if (instance.VoxelGrid == 0)
        {
            continue;
        }
        ColliderSet section;
        section.VoxelGrid = instance.VoxelGrid;
        const StartStatus cooked = cookSet({&instance, 1}, section);
        if (cooked != StartStatus::Ready)
        {
            return cooked;
        }
        if (mColliders.TryAdd(Move(section)) == false)
        {
            return StartStatus::GeometryUnavailable;
        }
    }
    refreshLowestWorldY();
    return StartStatus::Ready;
}

WalkingController::StartStatus WalkingController::cookSet(BorrowedView<const StaticColliderInstance> instances,
                                                          ColliderSet& inoutSet) noexcept
{
    usize triangleCount = 0;
    usize vertexCount = 0;
    for (const StaticColliderInstance& instance : instances)
    {
        if (instance.Group != inoutSet.Group || instance.VoxelGrid != inoutSet.VoxelGrid)
        {
            continue;
        }
        triangleCount += instance.TriangleIndices.GetSize() / TRIANGLE_CORNER_COUNT;
        const usize positionCount = instance.PositionsMesh.GetSize();
        // Each instance gets its own world-space copy of its mesh vertices.
        if (positionCount > MAX_COLLISION_VERTICES - vertexCount)
        {
            return StartStatus::GeometryTooLarge;
        }
        vertexCount += positionCount;
    }
    if (triangleCount == 0)
    {
        return StartStatus::Ready;
    }
    // One shared vertex array and one index array: support triangles fill it from the front and obstacle
    // triangles from the back, so neither partition needs a second reservation.
    Array<math::Vector3> positionsWorld;
    Array<uint32> indices;
    if (positionsWorld.TryEnsureCapacity(vertexCount) == false ||
        indices.TryResize(triangleCount * TRIANGLE_CORNER_COUNT) == false)
    {
        return StartStatus::GeometryUnavailable;
    }
    usize supportEnd = 0;
    usize obstacleBegin = indices.GetSize();
    for (const StaticColliderInstance& instance : instances)
    {
        if (instance.Group != inoutSet.Group || instance.VoxelGrid != inoutSet.VoxelGrid)
        {
            continue;
        }
        const BorrowedView<const math::Vector3> positionsMesh = instance.PositionsMesh;
        const BorrowedView<const uint32> meshIndices = instance.TriangleIndices;
        const uint32 baseVertex = static_cast<uint32>(positionsWorld.GetSize());
        for (const math::Vector3 positionMesh : positionsMesh)
        {
            if (positionsWorld.TryAdd(math::TransformPoint(instance.MeshToWorld, positionMesh)) == false)
            {
                return StartStatus::GeometryUnavailable;
            }
        }
        const math::Affine3& transform = instance.MeshToWorld;
        const bool isReflected =
            instance.VoxelGrid != 0 &&
            math::Dot(math::Cross(transform.Columns[0], transform.Columns[1]), transform.Columns[2]) < 0;
        for (usize index = 0; index < meshIndices.GetSize(); index += TRIANGLE_CORNER_COUNT)
        {
            const uint32 first = meshIndices[index];
            const uint32 second = meshIndices[index + (isReflected == true ? 2 : 1)];
            const uint32 third = meshIndices[index + (isReflected == true ? 1 : 2)];
            if (first >= positionsMesh.GetSize() || second >= positionsMesh.GetSize() ||
                third >= positionsMesh.GetSize())
            {
                return StartStatus::GeometryUnavailable;
            }
            const bool isSupport = IsSupportFace(positionsWorld[baseVertex + first],
                                                 positionsWorld[baseVertex + second],
                                                 positionsWorld[baseVertex + third]);
            usize corner = supportEnd;
            if (isSupport == true)
            {
                supportEnd += TRIANGLE_CORNER_COUNT;
            }
            else
            {
                obstacleBegin -= TRIANGLE_CORNER_COUNT;
                corner = obstacleBegin;
            }
            indices[corner] = baseVertex + first;
            indices[corner + 1] = baseVertex + second;
            indices[corner + 2] = baseVertex + third;
        }
    }
    const BorrowedView<const math::Vector3> positionsView(positionsWorld.GetData(), positionsWorld.GetSize());
    const StartStatus support =
        CookPartition(positionsView, BorrowedView<const uint32>(indices.GetData(), supportEnd), inoutSet.Support);
    if (support != StartStatus::Ready)
    {
        return support;
    }
    return CookPartition(
        positionsView,
        BorrowedView<const uint32>(indices.GetData() + obstacleBegin, indices.GetSize() - obstacleBegin),
        inoutSet.Obstacle);
}

bool WalkingController::HasLineOfSight(math::Vector3d targetWorld) const noexcept
{
    if (mIsPlaced == false || math::IsFinite(targetWorld) == false)
    {
        return false;
    }
    const math::Vector3d eyeWorld = mCenterWorld + ComputeCenterToEye(getBodyDimensions());
    const math::Vector3d offsetWorld = targetWorld - eyeWorld;
    const float64 distanceMetres = math::Length(offsetWorld);
    if (distanceMetres <= CONTACT_SKIN_METRES)
    {
        return true;
    }
    const math::Vector3d directionWorld = offsetWorld * (1 / distanceMetres);
    const auto hasClearSegment = [](const collision::TriangleMesh& mesh, const collision::RaycastInput& ray) noexcept {
        collision::RaycastResult hit;
        return mesh.IsCooked() == false ||
               (mesh.RaycastClosest(ray, hit) == collision::Status::Success && hit.HasHit == false);
    };
    for (const ColliderSet& set : mColliders)
    {
        if (set.IsEnabled == false)
        {
            continue;
        }
        const collision::RaycastInput ray =
            set.HasNonIdentityPose == false
                ? collision::RaycastInput
                {
                    .OriginMesh = eyeWorld,
                    .DirectionMesh = directionWorld,
                    .MaxDistanceMeters = distanceMetres - CONTACT_SKIN_METRES,
                }
                : collision::RaycastInput
                {
                    .OriginMesh = RotateVector(set.InverseRotation, eyeWorld - set.Pose.TranslationWorld),
                    .DirectionMesh = RotateVector(set.InverseRotation, directionWorld),
                    .MaxDistanceMeters = distanceMetres - CONTACT_SKIN_METRES,
                };
        if (hasClearSegment(set.Support, ray) == false || hasClearSegment(set.Obstacle, ray) == false)
        {
            return false;
        }
    }
    return true;
}

const WalkingController::ColliderSet* WalkingController::findGroupOrNull(uint32 group) const noexcept
{
    if (group == 0)
    {
        return nullptr;
    }
    for (const ColliderSet& set : mColliders)
    {
        if (set.Group == group)
        {
            return &set;
        }
    }
    return nullptr;
}

void WalkingController::refreshLowestWorldY() noexcept
{
    float64 lowestWorldY = static_cast<float64>(collision::MAX_COORDINATE_METERS);
    for (const ColliderSet& set : mColliders)
    {
        if (set.IsEnabled == false)
        {
            continue;
        }
        if (set.Support.IsCooked() == true)
        {
            const float64 minY = set.HasNonIdentityPose == false
                                     ? static_cast<float64>(set.Support.GetBoundsMesh().Min.Y)
                                     : ComputeTransformedMinY(set.Support.GetBoundsMesh(), set.Pose);
            lowestWorldY = math::Min(lowestWorldY, minY);
        }
        if (set.Obstacle.IsCooked() == true)
        {
            const float64 minY = set.HasNonIdentityPose == false
                                     ? static_cast<float64>(set.Obstacle.GetBoundsMesh().Min.Y)
                                     : ComputeTransformedMinY(set.Obstacle.GetBoundsMesh(), set.Pose);
            lowestWorldY = math::Min(lowestWorldY, minY);
        }
    }
    mLowestWorldY = lowestWorldY;
}

bool WalkingController::hasGeometry() const noexcept
{
    for (const ColliderSet& set : mColliders)
    {
        if (set.Support.IsCooked() == true || set.Obstacle.IsCooked() == true)
        {
            return true;
        }
    }
    return false;
}

bool WalkingController::SetGroupEnabled(uint32 group, bool isEnabled) noexcept
{
    for (ColliderSet& set : mColliders)
    {
        if (group == 0 || set.Group != group)
        {
            continue;
        }
        const bool wasEnabled = set.IsEnabled;
        set.IsEnabled = isEnabled;
        if (isEnabled == true && wasEnabled == false && mIsPlaced == true)
        {
            Hit support;
            Hit obstacle;
            castSet(set, mCenterWorld, {}, ComputeHalfExtent(getBodyDimensions()), support, obstacle);
            if (support.IsPenetrating == true || obstacle.IsPenetrating == true)
            {
                set.IsEnabled = false;
                return false;
            }
        }
        refreshLowestWorldY();
        return true;
    }
    return false;
}

bool WalkingController::CanSetGroupPose(uint32 group, const ColliderGroupPose& pose) const noexcept
{
    const ColliderSet* setOrNull = findGroupOrNull(group);
    if (setOrNull == nullptr)
    {
        return false;
    }
    ColliderGroupPose normalizedPose;
    math::Quaternion inverseRotation;
    if (TryNormalizeGroupPose(pose, normalizedPose, inverseRotation) == false)
    {
        return false;
    }
    if (mIsPlaced == false || setOrNull->IsEnabled == false)
    {
        return true;
    }
    ColliderSet candidate;
    candidate.Pose = normalizedPose;
    candidate.InverseRotation = inverseRotation;
    candidate.Group = setOrNull->Group;
    candidate.IsEnabled = true;
    candidate.HasNonIdentityPose = HasNonIdentityGroupPose(normalizedPose);
    candidate.HasRotation = HasGroupRotation(normalizedPose.Rotation);
    const math::Vector3d halfExtentMetres = ComputeHalfExtent(getBodyDimensions());
    Hit support;
    Hit obstacle;
    if (candidate.HasNonIdentityPose == false)
    {
        support = castMesh(setOrNull->Support, mCenterWorld, {}, halfExtentMetres, true);
        obstacle = castMesh(setOrNull->Obstacle, mCenterWorld, {}, halfExtentMetres, false);
    }
    else if (candidate.HasRotation == false)
    {
        const math::Vector3d centerGroup = mCenterWorld - candidate.Pose.TranslationWorld;
        support = castMesh(setOrNull->Support, centerGroup, {}, halfExtentMetres, true);
        obstacle = castMesh(setOrNull->Obstacle, centerGroup, {}, halfExtentMetres, false);
    }
    else
    {
        const math::Vector3d centerGroup =
            RotateVector(candidate.InverseRotation, mCenterWorld - candidate.Pose.TranslationWorld);
        support = castRotatedMesh(setOrNull->Support, candidate, centerGroup, {}, halfExtentMetres);
        obstacle = castRotatedMesh(setOrNull->Obstacle, candidate, centerGroup, {}, halfExtentMetres);
    }
    return support.IsPenetrating == false && obstacle.IsPenetrating == false;
}

bool WalkingController::SetGroupPose(uint32 group, const ColliderGroupPose& pose) noexcept
{
    for (ColliderSet& set : mColliders)
    {
        if (group == 0 || set.Group != group)
        {
            continue;
        }
        ColliderGroupPose normalizedPose;
        math::Quaternion inverseRotation;
        if (TryNormalizeGroupPose(pose, normalizedPose, inverseRotation) == false)
        {
            return false;
        }
        const ColliderGroupPose previousPose = set.Pose;
        const math::Quaternion previousInverseRotation = set.InverseRotation;
        const bool wasNonIdentityPose = set.HasNonIdentityPose;
        const bool wasRotated = set.HasRotation;
        set.Pose = normalizedPose;
        set.InverseRotation = inverseRotation;
        set.HasNonIdentityPose = HasNonIdentityGroupPose(normalizedPose);
        set.HasRotation = HasGroupRotation(normalizedPose.Rotation);
        if (mIsPlaced == true && set.IsEnabled == true)
        {
            Hit support;
            Hit obstacle;
            castSet(set, mCenterWorld, {}, ComputeHalfExtent(getBodyDimensions()), support, obstacle);
            if (support.IsPenetrating == true || obstacle.IsPenetrating == true)
            {
                set.Pose = previousPose;
                set.InverseRotation = previousInverseRotation;
                set.HasNonIdentityPose = wasNonIdentityPose;
                set.HasRotation = wasRotated;
                return false;
            }
        }
        refreshLowestWorldY();
        return true;
    }
    return false;
}

WalkingController::StartStatus
WalkingController::ReplaceGroups(BorrowedView<const uint32> groups,
                                 BorrowedView<const StaticColliderInstance> instances) noexcept
{
    // Groups remain after a replacement empties them, so a World that lost its last surface accepts new ones.
    if (mColliders.IsEmpty() == true)
    {
        return StartStatus::NoGeometry;
    }
    if (groups.IsValid() == false || instances.IsValid() == false)
    {
        return StartStatus::GeometryUnavailable;
    }
    for (const StaticColliderInstance& instance : instances)
    {
        bool isListed = false;
        for (const uint32 group : groups)
        {
            isListed = isListed == true || group == instance.Group;
        }
        if (isListed == false || instance.PositionsMesh.IsValid() == false ||
            instance.TriangleIndices.IsValid() == false ||
            instance.TriangleIndices.GetSize() % TRIANGLE_CORNER_COUNT != 0)
        {
            return StartStatus::GeometryUnavailable;
        }
    }
    Array<ColliderSet> candidates;
    if (candidates.TryResize(groups.GetSize()) == false ||
        mColliders.TryEnsureCapacity(mColliders.GetSize() + groups.GetSize()) == false)
    {
        return StartStatus::GeometryUnavailable;
    }
    for (usize index = 0; index < groups.GetSize(); ++index)
    {
        ColliderSet& candidate = candidates[index];
        if (groups[index] == 0)
        {
            return StartStatus::GeometryUnavailable;
        }
        candidate.Group = groups[index];
        const ColliderSet* currentOrNull = findGroupOrNull(groups[index]);
        if (currentOrNull != nullptr)
        {
            candidate.Pose = currentOrNull->Pose;
            candidate.InverseRotation = currentOrNull->InverseRotation;
            candidate.IsEnabled = currentOrNull->IsEnabled;
            candidate.HasNonIdentityPose = currentOrNull->HasNonIdentityPose;
            candidate.HasRotation = currentOrNull->HasRotation;
        }
        const StartStatus cooked = cookSet(instances, candidate);
        if (cooked != StartStatus::Ready)
        {
            return cooked;
        }
        if (mIsPlaced == true && candidate.IsEnabled == true)
        {
            Hit support;
            Hit obstacle;
            castSet(candidate, mCenterWorld, {}, ComputeHalfExtent(getBodyDimensions()), support, obstacle);
            if (support.IsPenetrating == true || obstacle.IsPenetrating == true)
            {
                return StartStatus::BodyObstructed;
            }
        }
    }
    for (ColliderSet& candidate : candidates)
    {
        ColliderSet* currentOrNull = nullptr;
        for (ColliderSet& set : mColliders)
        {
            currentOrNull = set.Group == candidate.Group ? &set : currentOrNull;
        }
        if (currentOrNull != nullptr)
        {
            *currentOrNull = Move(candidate);
        }
        else
        {
            // Capacity was reserved for every listed group, so this never allocates.
            [[maybe_unused]] const bool isAdded = mColliders.TryAdd(Move(candidate));
            LUDUS_ASSERT(isAdded == true);
        }
    }
    const float64 previousLowestWorldY = mLowestWorldY;
    refreshLowestWorldY();
    mLowestWorldY = math::Min(previousLowestWorldY, mLowestWorldY);
    return StartStatus::Ready;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a box is a center and half its size.
bool WalkingController::GetBodyBox(math::Vector3d& outCenterWorld, math::Vector3d& outHalfExtentsMetres) const noexcept
{
    if (mIsPlaced == false)
    {
        return false;
    }
    outCenterWorld = mCenterWorld;
    outHalfExtentsMetres = ComputeHalfExtent(getBodyDimensions());
    return true;
}

WalkingController::Hit WalkingController::chooseNearest(const Hit& first, const Hit& second) noexcept
{
    if (second.HasContact == false || first.IsPenetrating == true)
    {
        return first;
    }
    if (first.HasContact == false || second.IsPenetrating == true)
    {
        return second;
    }
    return first.Fraction <= second.Fraction ? first : second;
}

WalkingController::Hit WalkingController::castMesh(const collision::TriangleMesh& mesh,
                                                   math::Vector3d centerWorld,
                                                   math::Vector3d movementWorld,
                                                   math::Vector3d halfExtentMetres,
                                                   bool isSupportMesh) noexcept
{
    Hit hit;
    if (mesh.IsCooked() == false)
    {
        return hit;
    }
    const collision::BoxCastInput input
    {
        .CenterMesh = centerWorld,
        .HalfExtentsMesh = halfExtentMetres,
        .TranslationMesh = movementWorld,
        .OverlapPolicy = collision::InitialOverlapPolicy::Report,
    };
    collision::BoxCastResult result;
    if (mesh.CastBoxClosest(input, result) != collision::Status::Success)
    {
        // A query the module cannot answer blocks like an overlap, so it can never let the player tunnel.
        hit.HasContact = true;
        hit.IsPenetrating = true;
        hit.Fraction = 0;
        return hit;
    }
    if (result.HasHit == false)
    {
        return hit;
    }
    hit.HasContact = true;
    hit.IsPenetrating = result.HasStartedOverlapping;
    hit.Fraction = result.Fraction;
    if (result.HasNormal == true)
    {
        hit.NormalWorld = result.NormalMesh;
        hit.IsWalkable = isSupportMesh == true && result.NormalMesh.Y >= MIN_WALKABLE_NORMAL_Y;
    }
    return hit;
}

WalkingController::Hit WalkingController::castRotatedMesh(const collision::TriangleMesh& mesh,
                                                          const ColliderSet& set,
                                                          math::Vector3d centerGroup,
                                                          math::Vector3d movementGroup,
                                                          math::Vector3d halfExtentMetres) noexcept
{
    Hit hit;
    if (mesh.IsCooked() == false)
    {
        return hit;
    }
    const collision::ConvexCastInput input
    {
        .Shape = collision::MakeBoxShape(halfExtentMetres),
        .PositionMesh = centerGroup,
        .OrientationMesh = set.InverseRotation,
        .TranslationMesh = movementGroup,
        .OverlapPolicy = collision::InitialOverlapPolicy::Report,
    };
    collision::ConvexCastResult result;
    if (mesh.CastConvexClosest(input, result) != collision::Status::Success)
    {
        // A query the module cannot answer blocks like an overlap, so it can never let the player tunnel.
        hit.HasContact = true;
        hit.IsPenetrating = true;
        hit.Fraction = 0;
        return hit;
    }
    if (result.HasHit == false)
    {
        return hit;
    }
    hit.HasContact = true;
    hit.IsPenetrating = result.HasStartedOverlapping;
    hit.Fraction = result.Fraction;
    if (result.HasNormal == true)
    {
        hit.NormalWorld = RotateVector(set.Pose.Rotation, result.NormalMesh);
        hit.IsWalkable = hit.NormalWorld.Y >= MIN_WALKABLE_NORMAL_Y;
    }
    return hit;
}

void WalkingController::castSet(const ColliderSet& set,
                                math::Vector3d centerWorld,
                                math::Vector3d movementWorld,
                                math::Vector3d halfExtentMetres,
                                Hit& inoutSupport,
                                Hit& inoutObstacle) noexcept
{
    if (set.HasNonIdentityPose == false)
    {
        inoutSupport =
            chooseNearest(inoutSupport, castMesh(set.Support, centerWorld, movementWorld, halfExtentMetres, true));
        inoutObstacle =
            chooseNearest(inoutObstacle, castMesh(set.Obstacle, centerWorld, movementWorld, halfExtentMetres, false));
        return;
    }
    if (set.HasRotation == false)
    {
        const math::Vector3d centerGroup = centerWorld - set.Pose.TranslationWorld;
        inoutSupport =
            chooseNearest(inoutSupport, castMesh(set.Support, centerGroup, movementWorld, halfExtentMetres, true));
        inoutObstacle =
            chooseNearest(inoutObstacle, castMesh(set.Obstacle, centerGroup, movementWorld, halfExtentMetres, false));
        return;
    }
    const math::Vector3d centerGroup = RotateVector(set.InverseRotation, centerWorld - set.Pose.TranslationWorld);
    const math::Vector3d movementGroup = RotateVector(set.InverseRotation, movementWorld);
    const Hit firstHit = castRotatedMesh(set.Support, set, centerGroup, movementGroup, halfExtentMetres);
    const Hit secondHit = castRotatedMesh(set.Obstacle, set, centerGroup, movementGroup, halfExtentMetres);
    // Rotation can tilt a rest-obstacle into a walkable surface or a rest-support into a wall.
    if (firstHit.IsWalkable == true)
    {
        inoutSupport = chooseNearest(inoutSupport, firstHit);
    }
    else
    {
        inoutObstacle = chooseNearest(inoutObstacle, firstHit);
    }
    if (secondHit.IsWalkable == true)
    {
        inoutSupport = chooseNearest(inoutSupport, secondHit);
    }
    else
    {
        inoutObstacle = chooseNearest(inoutObstacle, secondHit);
    }
}

WalkingController::Hit WalkingController::cast(math::Vector3d centerWorld, math::Vector3d movementWorld) const noexcept
{
    return castBody(centerWorld, movementWorld, ComputeHalfExtent(getBodyDimensions()));
}

WalkingController::Hit WalkingController::castBody(math::Vector3d centerWorld,
                                                   math::Vector3d movementWorld,
                                                   math::Vector3d halfExtentMetres) const noexcept
{
    Hit support;
    Hit obstacle;
    for (const ColliderSet& set : mColliders)
    {
        if (set.IsEnabled == true)
        {
            castSet(set, centerWorld, movementWorld, halfExtentMetres, support, obstacle);
        }
    }
    if (support.HasContact == false || obstacle.IsPenetrating == true)
    {
        return obstacle.HasContact == true ? obstacle : support;
    }
    if (obstacle.HasContact == false || support.IsPenetrating == true)
    {
        return support;
    }
    Hit nearest = support.Fraction <= obstacle.Fraction ? support : obstacle;
    const bool isDownward = movementWorld.X == 0 && movementWorld.Z == 0 && movementWorld.Y < 0;
    if (isDownward == true && support.IsWalkable == true &&
        math::Abs(support.Fraction - obstacle.Fraction) <= CONTACT_FRACTION_TOLERANCE)
    {
        // A stair riser and its tread share the landing time. Keep the earliest
        // obstruction, but prefer the tread's support normal over the riser edge.
        nearest.NormalWorld = support.NormalWorld;
        nearest.IsWalkable = true;
    }
    return nearest;
}

const WalkingBodyDimensions& WalkingController::getBodyDimensions() const noexcept
{
    return mStance == WalkingStance::Standing ? mDimensions.Standing : mDimensions.Crouched;
}

StanceResult WalkingController::applyStance(StanceRequest request) noexcept
{
    const WalkingStance stance = request == StanceRequest::Stand ? WalkingStance::Standing : WalkingStance::Crouched;
    if (stance == mStance)
    {
        return StanceResult::Applied;
    }
    const math::Vector3d halfExtentMetres =
        ComputeHalfExtent(stance == WalkingStance::Standing ? mDimensions.Standing : mDimensions.Crouched);
    math::Vector3d centerWorld = mCenterWorld;
    centerWorld.Y += halfExtentMetres.Y - ComputeHalfExtent(getBodyDimensions()).Y;
    if (castBody(centerWorld, {}, halfExtentMetres).IsPenetrating == true)
    {
        return StanceResult::InsufficientClearance;
    }
    mCenterWorld = centerWorld;
    mStance = stance;
    return StanceResult::Applied;
}

AssistedStepResult WalkingController::findAssistedLanding(const AssistedStepContext& context,
                                                          math::Vector3d& outCenterWorld) const noexcept
{
    if (mIsPlaced == false || mIsGrounded == false || context.HasTarget == false ||
        math::IsFinite(context.LandingFeetWorld) == false)
    {
        return AssistedStepResult::Unavailable;
    }
    const float64 halfHeightMetres = ComputeHalfExtent(getBodyDimensions()).Y;
    const math::Vector3d feetWorld = mCenterWorld - math::Vector3d{0, halfHeightMetres, 0};
    const math::Vector3d deltaWorld = context.LandingFeetWorld - feetWorld;
    const math::Vector3d traverseWorld{deltaWorld.X, 0, deltaWorld.Z};
    const float64 reachSquared = math::LengthSquared(traverseWorld);
    if (deltaWorld.Y <= STEP_HEIGHT_METRES || deltaWorld.Y > MAX_ASSISTED_RISE_METRES || reachSquared <= 0 ||
        reachSquared > MAX_ASSISTED_REACH_METRES * MAX_ASSISTED_REACH_METRES)
    {
        return AssistedStepResult::Unavailable;
    }
    if (context.IsEligible == false)
    {
        return AssistedStepResult::Ineligible;
    }
    const math::Vector3d liftWorld{0, deltaWorld.Y + ASSISTED_TRAVERSE_CLEARANCE_METRES, 0};
    const math::Vector3d raisedWorld = mCenterWorld + liftWorld;
    const math::Vector3d aboveLandingWorld = raisedWorld + traverseWorld;
    if (IsWithinQueryEnvelope(raisedWorld) == false || IsWithinQueryEnvelope(aboveLandingWorld) == false ||
        cast(mCenterWorld, liftWorld).HasContact == true || cast(raisedWorld, traverseWorld).HasContact == true)
    {
        return AssistedStepResult::PathObstructed;
    }
    constexpr math::Vector3d DESCENT_WORLD{0, -GROUND_SNAP_METRES, 0};
    const Hit landing = cast(aboveLandingWorld, DESCENT_WORLD);
    const float64 supportY = aboveLandingWorld.Y + DESCENT_WORLD.Y * landing.Fraction - halfHeightMetres;
    if (landing.IsWalkable == false || landing.IsPenetrating == true ||
        math::Abs(supportY - context.LandingFeetWorld.Y) > ASSISTED_LANDING_TOLERANCE_METRES)
    {
        return AssistedStepResult::LandingObstructed;
    }
    const math::Vector3d centerWorld =
        aboveLandingWorld + DESCENT_WORLD * ComputeSafeFraction(DESCENT_WORLD, landing.Fraction);
    if (cast(centerWorld, {}).IsPenetrating == true)
    {
        return AssistedStepResult::LandingObstructed;
    }
    outCenterWorld = centerWorld;
    return AssistedStepResult::Ready;
}

AssistedStepResult WalkingController::applyAssistedStep(const AssistedStepContext& context) noexcept
{
    if (mHasPendingLanding == false || context.LandingFeetWorld != mPendingLandingFeetWorld)
    {
        return AssistedStepResult::Unavailable;
    }
    math::Vector3d landingCenterWorld;
    const AssistedStepResult result = findAssistedLanding(context, landingCenterWorld);
    if (result != AssistedStepResult::Ready)
    {
        return result;
    }
    mCenterWorld = landingCenterWorld;
    mVerticalSpeed = 0;
    return AssistedStepResult::Completed;
}

AssistedStepResult WalkingController::PreviewAssistedStep(const AssistedStepContext& context) const noexcept
{
    math::Vector3d centerWorld;
    return findAssistedLanding(context, centerWorld);
}

bool WalkingController::tryStep(math::Vector3d movementWorld, math::Vector3d& outCenterWorld) const noexcept
{
    constexpr math::Vector3d STEP_UP_WORLD{0, STEP_HEIGHT_METRES, 0};
    if (cast(mCenterWorld, STEP_UP_WORLD).HasContact == true)
    {
        return false;
    }
    const math::Vector3d raisedWorld = mCenterWorld + STEP_UP_WORLD;
    if (cast(raisedWorld, movementWorld).HasContact == true)
    {
        return false;
    }
    const math::Vector3d movedWorld = raisedWorld + movementWorld;
    constexpr math::Vector3d STEP_DOWN_WORLD{0, -STEP_HEIGHT_METRES - GROUND_SNAP_METRES, 0};
    const Hit landing = cast(movedWorld, STEP_DOWN_WORLD);
    if (landing.IsWalkable == false)
    {
        return false;
    }
    outCenterWorld = movedWorld + STEP_DOWN_WORLD * ComputeSafeFraction(STEP_DOWN_WORLD, landing.Fraction);
    return true;
}

void WalkingController::walk(math::Vector3d movementWorld) noexcept
{
    for (uint32 contact = 0; contact < MAX_SLIDE_CONTACTS && math::LengthSquared(movementWorld) > 0; ++contact)
    {
        const Hit hit = cast(mCenterWorld, movementWorld);
        if (hit.HasContact == false)
        {
            mCenterWorld = mCenterWorld + movementWorld;
            return;
        }
        if (hit.IsPenetrating == true)
        {
            return;
        }
        math::Vector3d steppedWorld;
        if (contact == 0 && mIsGrounded == true && hit.IsWalkable == false &&
            tryStep(movementWorld, steppedWorld) == true)
        {
            mCenterWorld = steppedWorld;
            return;
        }
        const float64 fraction = ComputeSafeFraction(movementWorld, hit.Fraction);
        mCenterWorld = mCenterWorld + movementWorld * fraction;
        math::Vector3d slideNormalWorld = hit.NormalWorld;
        if (hit.IsWalkable == false)
        {
            slideNormalWorld.Y = 0;
            if (TryNormalize(slideNormalWorld, slideNormalWorld) == false)
            {
                return;
            }
        }
        movementWorld = movementWorld * (1 - fraction);
        const float64 intoSurface = math::Dot(movementWorld, slideNormalWorld);
        if (intoSurface >= 0)
        {
            return;
        }
        movementWorld = movementWorld - slideNormalWorld * intoSurface;
    }
}

JumpResult WalkingController::tick(math::Vector3d velocityWorld, bool shouldJump) noexcept
{
    JumpResult jump = JumpResult::None;
    if (shouldJump == true)
    {
        jump = JumpResult::Unavailable;
        if ((mIsGrounded == true || mHasLedgeGrace == true) && mJump.TakeoffSpeedMetresPerSecond > 0)
        {
            mVerticalSpeed = mJump.TakeoffSpeedMetresPerSecond;
            mIsGrounded = false;
            mHasLedgeGrace = false;
            jump = JumpResult::TookOff;
        }
    }
    const bool wasGrounded = mIsGrounded;
    walk(velocityWorld * TICK_SECONDS);
    mVerticalSpeed -= GRAVITY_METRES_PER_SECOND_SQUARED * TICK_SECONDS;
    const float64 distance = mVerticalSpeed * TICK_SECONDS;
    const math::Vector3d verticalWorld{0, wasGrounded == true ? math::Min(distance, -GROUND_SNAP_METRES) : distance, 0};
    const Hit hit = cast(mCenterWorld, verticalWorld);
    mIsGrounded = hit.IsWalkable == true && verticalWorld.Y < 0;
    if (hit.HasContact == true)
    {
        mCenterWorld = mCenterWorld + verticalWorld * ComputeSafeFraction(verticalWorld, hit.Fraction);
        mVerticalSpeed = 0;
    }
    else
    {
        // The extra ground probe must never accelerate a fall over a ledge.
        mCenterWorld.Y += distance;
    }
    if (mIsGrounded == true)
    {
        mHasLedgeGrace = true;
        mUnsupportedTicks = 0;
    }
    else if (mHasLedgeGrace == true)
    {
        ++mUnsupportedTicks;
        mHasLedgeGrace = mUnsupportedTicks <= mLedgeGraceTicks;
    }
    if (mCenterWorld.Y < mLowestWorldY - FALL_LIMIT_BELOW_WORLD_METRES || IsWithinQueryEnvelope(mCenterWorld) == false)
    {
        mCenterWorld = mSpawnCenterWorld;
        mStance = WalkingStance::Standing;
        mVerticalSpeed = 0;
        mIsGrounded = false;
        mHasLedgeGrace = false;
    }
    return jump;
}

math::Vector3d WalkingController::Advance(math::Vector3d velocityWorld, float64 deltaSeconds, bool shouldJump) noexcept
{
    return Advance({ .VelocityWorld = velocityWorld, .ShouldJump = shouldJump }, deltaSeconds).EyeWorld;
}

WalkingUpdate WalkingController::Advance(const WalkingInput& input, float64 deltaSeconds) noexcept
{
    WalkingUpdate update;
    if (mIsPlaced == true && math::IsFinite(deltaSeconds) == true && deltaSeconds > 0 &&
        math::IsFinite(input.VelocityWorld) == true)
    {
        if ((input.Stance == StanceRequest::Stand || input.Stance == StanceRequest::Crouch) &&
            input.Stance != mLastStanceRequest)
        {
            mPendingStanceRequest = input.Stance;
        }
        mLastStanceRequest = input.Stance;
        if (input.IsAssistedStepHeld == true && mWasAssistedStepHeld == false && mHasPendingAssistedStep == false)
        {
            mPendingLandingFeetWorld = input.AssistedStep.LandingFeetWorld;
            mHasPendingLanding = input.AssistedStep.HasTarget;
            mHasPendingAssistedStep = true;
        }
        mWasAssistedStepHeld = input.IsAssistedStepHeld;
        const bool isJumpPressed = input.IsJumpHeld == true && mWasJumpHeld == false;
        mWasJumpHeld = input.IsJumpHeld;
        mShouldJump = mShouldJump == true || input.ShouldJump == true || isJumpPressed == true;
        mPendingTicks += math::Min(deltaSeconds, MAX_ELAPSED_SECONDS) * TICKS_PER_SECOND;
        while (mPendingTicks >= 1)
        {
            mPendingTicks -= 1;
            if (mPendingStanceRequest == StanceRequest::None && mHasPendingAssistedStep == false)
            {
                const JumpResult jump = tick({input.VelocityWorld.X, 0, input.VelocityWorld.Z}, mShouldJump);
                if (jump != JumpResult::None)
                {
                    update.Jump = jump;
                }
                mShouldJump = false;
                continue;
            }
            if (mPendingStanceRequest != StanceRequest::None)
            {
                update.StanceChange = applyStance(mPendingStanceRequest);
                mPendingStanceRequest = StanceRequest::None;
            }
            if (mHasPendingAssistedStep == true)
            {
                mHasPendingAssistedStep = false;
                update.AssistedStep = applyAssistedStep(input.AssistedStep);
            }
        }
    }
    update.EyeWorld = mCenterWorld + ComputeCenterToEye(getBodyDimensions());
    update.FeetWorld = mCenterWorld - math::Vector3d{0, ComputeHalfExtent(getBodyDimensions()).Y, 0};
    update.Stance = mStance;
    update.IsGrounded = mIsGrounded;
    return update;
}
} // namespace ludus::gameplay::traversal
