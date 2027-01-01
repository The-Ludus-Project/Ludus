// Native gameplay camera fixture for C2: a chase camera constrained against a PhysicsCollision world through the
// CollisionWorldCameraQueries adapter. Walls, corners, a sliding door, a pillar orbit, an obstructed anchor and a
// moving blocker that crosses the boom while the subject rounds a corner, replayed at fixed 60 Hz ticks.
//
// Every accepted tick is checked against the known box geometry with independent analytic distances: endpoint
// clearance of the guard sphere, near-plane corners outside every blocker, a clear path from the anchor to the eye
// and, unless the director reported a cut, a clear path from the previous accepted eye.
//
// The moving-blocker case follows Hamazaki et al., "Collision-Free Chase-Camera Movement in a 3D Virtual
// Environment", I3D 2009 poster (https://web.cs.wpi.edu/~gogo/papers/Hamazaki_ChaseCamera_i3d_2009.pdf), which
// motivates a chase camera rounding a corner past a moving obstacle; Ludus tests its sweep-based local recovery
// rather than their planner. The arrival variants follow the scenario-to-parameter-range progression of Menzel,
// Bagschik and Maurer, "Scenarios for Development, Test and Validation of Automated Vehicles", 2018
// (https://arxiv.org/abs/1801.08598): one behavioral scenario, a small timing range around the corner tick, and
// concrete replays at one tick before, at and after it.
//
// The visibility replay follows the occlusion measurement of Marc Christie and Patrick Olivier, "Camera Control in
// Computer Graphics: Models, Techniques and Applications", SIGGRAPH Asia 2009 course, Part V, slides 107-110
// (https://history.siggraph.org/wp-content/uploads/2025/07/2009-SA_Courses_Christie_Camera-Control-in-Computer-Graphics.pdf).
// It compares one center ray with weighted region probes; a dense silhouette oracle built from the known boxes
// judges both without using the collision backend.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/collision.hpp>
#include <ludus/gameplay/camera/control.hpp>
#include <ludus/gameplay/camera/director.hpp>
#include <ludus/gameplay/camera/evaluation.hpp>
#include <ludus/gameplay/camera/physics/collision_world_queries.hpp>
#include <ludus/gameplay/camera/tracked_shot.hpp>
#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/collision/convex_shape.h>
#include <ludus/physics/collision/geometry_store.h>
#include <ludus/physics/collision/status.h>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::gameplay::camera;
namespace math = ludus::foundation::math;
namespace collision = ludus::physics::collision;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;
using physics::CollisionWorldCameraQueries;

namespace
{
constexpr usize MAX_BOXES = 8;
constexpr float64 TICK_SECONDS = 1.0 / 60.0;
constexpr float32 ASPECT = 16.0F / 9.0F;
constexpr uint64 SUBJECT = 1;
/// Allowed shortfall, in world units, of an analytic clearance below the guard radius (cast contact tolerance and
/// the float32 rotation of the eye offset).
constexpr float64 CLEARANCE_TOLERANCE = 1.0e-5;
constexpr uint32 SEGMENT_SEARCH_ITERATIONS = 200;
constexpr float64 GOLDEN_SECTION = 0.6180339887498949;

/// Axis-aligned box blocker: the fixture's analytic truth and its collider.
struct Box final
{
    math::Vector3d Center{};
    math::Vector3d HalfExtents{};
    uint64 Binding = 0;
    collision::ColliderHandle Collider{};
};

/// Distance from a point to a box; zero inside.
float64 GetPointBoxDistance(math::Vector3d point, const Box& box)
{
    const math::Vector3d offset = point - box.Center;
    const math::Vector3d outside{math::Max(math::Abs(offset.X) - box.HalfExtents.X, 0.0),
                                 math::Max(math::Abs(offset.Y) - box.HalfExtents.Y, 0.0),
                                 math::Max(math::Abs(offset.Z) - box.HalfExtents.Z, 0.0)};
    return math::Length(outside);
}

/// Smallest distance from a segment to a box. The distance along a segment is convex, so a golden-section search
/// converges to the minimum independently of the collision backend.
float64 GetSegmentBoxDistance(math::Vector3d start, math::Vector3d end, const Box& box)
{
    float64 low = 0;
    float64 high = 1;
    for (uint32 i = 0; i < SEGMENT_SEARCH_ITERATIONS; ++i)
    {
        const float64 first = high - (high - low) * GOLDEN_SECTION;
        const float64 second = low + (high - low) * GOLDEN_SECTION;
        const float64 firstDistance = GetPointBoxDistance(start + (end - start) * first, box);
        const float64 secondDistance = GetPointBoxDistance(start + (end - start) * second, box);
        if (firstDistance <= secondDistance)
        {
            high = second;
        }
        else
        {
            low = first;
        }
    }
    const float64 middle = 0.5 * (low + high);
    return math::Min(math::Min(GetPointBoxDistance(start, box), GetPointBoxDistance(end, box)),
                     GetPointBoxDistance(start + (end - start) * middle, box));
}

/// A collision world of boxes the fixture can move between ticks.
class Scene final
{
public:
    Scene()
    {
        REQUIRE(mStore.TryInitialize({ .MaxShapes = MAX_BOXES }) == collision::Status::Success);
        REQUIRE(mWorld.TryInitialize(mStore, { .MaxColliders = MAX_BOXES }) == collision::Status::Success);
    }

    usize Add(math::Vector3d center, math::Vector3d halfExtents, uint64 binding)
    {
        REQUIRE(mCount < MAX_BOXES);
        collision::ShapeHandle shape;
        REQUIRE(mStore.TryAddPrimitive({ .Kind = collision::ConvexShapeKind::Box, .HalfExtentsMeters = halfExtents },
                                       shape) == collision::Status::Success);
        Box& box = mBoxes[mCount];
        box = { .Center = center, .HalfExtents = halfExtents, .Binding = binding };
        REQUIRE(mWorld.TryCreateCollider({ .Shape = shape, .Pose = { .PositionWorld = center }, .Binding = binding },
                                         box.Collider) == collision::Status::Success);
        REQUIRE(mStore.TryRelease(shape) == collision::Status::Success);
        ++mCount;
        return mCount - 1;
    }

    void Move(usize index, math::Vector3d center)
    {
        Box& box = mBoxes[index];
        box.Center = center;
        REQUIRE(mWorld.TrySetColliderPose(box.Collider, { .PositionWorld = center }) == collision::Status::Success);
    }

    /// Update one director against this tick's snapshot through the physics adapter.
    CameraStatus Update(CameraDirector& inoutDirector,
                        CameraFrameInput frame,
                        uint64 sceneRevision,
                        CameraSample& outSample,
                        CameraDirectorTrace& outTrace)
    {
        collision::CollisionReadView view;
        REQUIRE(mWorld.TryAcquireReadView(view) == collision::Status::Success);
        const CollisionWorldCameraQueries queries(view, {}, sceneRevision);
        frame.CollisionQueriesOrNull = &queries;
        frame.ViewportAspect = ASPECT;
        const CameraStatus status = inoutDirector.TryUpdate(frame, outSample, &outTrace);
        view.Release();
        return status;
    }

    /// Evaluate one tracked shot against this snapshot through the physics adapter.
    CameraStatus Evaluate(TrackedShot& inoutShot, const CameraSample& tracked, uint64 timeUs, CameraSample& outSample)
    {
        collision::CollisionReadView view;
        REQUIRE(mWorld.TryAcquireReadView(view) == collision::Status::Success);
        const CollisionWorldCameraQueries queries(view, {}, 1);
        const CameraStatus status =
            inoutShot.Evaluate(tracked,
                               { .TimeUs = timeUs, .ViewportAspect = ASPECT, .CollisionOrNull = &queries },
                               outSample);
        view.Release();
        return status;
    }

    [[nodiscard]] float64 GetPointClearance(math::Vector3d point) const
    {
        float64 clearance = 1.0e30;
        for (usize i = 0; i < mCount; ++i)
        {
            clearance = math::Min(clearance, GetPointBoxDistance(point, mBoxes[i]));
        }
        return clearance;
    }

    [[nodiscard]] float64 GetSegmentClearance(math::Vector3d start, math::Vector3d end) const
    {
        float64 clearance = 1.0e30;
        for (usize i = 0; i < mCount; ++i)
        {
            clearance = math::Min(clearance, GetSegmentBoxDistance(start, end, mBoxes[i]));
        }
        return clearance;
    }

    [[nodiscard]] usize GetCount() const
    {
        return mCount;
    }

    [[nodiscard]] const Box& Get(usize index) const
    {
        return mBoxes[index];
    }

private:
    collision::GeometryStore mStore;
    collision::CollisionWorld mWorld;
    Box mBoxes[MAX_BOXES]{};
    usize mCount = 0;
};

CameraLens MakeLens()
{
    return { .Projection = CameraProjection::PerspectiveInfinite, .VerticalFov = 1.2F, .NearPlane = 0.1F };
}

CameraRigRequest MakeChase(const CameraCollisionParameters& collisionParameters)
{
    return
    {
        .Definition =
        {
            .Recipe = CameraRecipe::Orbit,
            .Lens = MakeLens(),
            .Orbit = { .PivotOffset = {0, 1.5F, 0}, .ShoulderOffset = {0.5F, 0, 0}, .ArmLength = 4 },
            .Collision = collisionParameters,
        },
        .BindingId = SUBJECT,
    };
}

CameraCollisionParameters MakeCollision()
{
    return
    {
        .IsEnabled = true,
        .MinimumBoomLength = 1.0F,
        .ShouldTryAlternateShoulder = true,
        .ShouldTryCenteredBoom = true,
    };
}

/// Independent safety checks of one accepted publication against the boxes posed for its tick.
void CheckSafety(const Scene& scene,
                 const CameraSample& sample,
                 const CameraDirectorTrace& trace,
                 const math::Vector3d* previousEyeOrNull)
{
    const CameraCollisionResult& result = trace.Collision;
    const math::Vector3d eye = sample.Pose.Position;
    const float64 guard = result.GuardRadius;
    REQUIRE(trace.IsCollisionSolved == true);
    CAPTURE(eye.X, eye.Y, eye.Z, guard, result.Candidate);
    CHECK(scene.GetPointClearance(eye) >= guard - CLEARANCE_TOLERANCE);

    // Near-plane rectangle corners lie strictly outside every blocker.
    const CameraLens lens = sample.Lens;
    const float32 halfHeight = lens.NearPlane * math::Sin(0.5F * lens.VerticalFov) / math::Cos(0.5F * lens.VerticalFov);
    const float32 halfWidth = ASPECT * halfHeight;
    const float32 signs[] = {-1.0F, 1.0F};
    for (const float32 x : signs)
    {
        for (const float32 y : signs)
        {
            const float32 cornerX = halfWidth * x;
            const float32 cornerY = halfHeight * y;
            const math::Vector3 corner = math::Rotate(sample.Pose.Orientation, {cornerX, cornerY, -lens.NearPlane});
            const math::Vector3d cornerWorld = eye + math::Vector3d{static_cast<float64>(corner.X),
                                                                    static_cast<float64>(corner.Y),
                                                                    static_cast<float64>(corner.Z)};
            CHECK(scene.GetPointClearance(cornerWorld) > 0);
        }
    }

    // The anchor still reaches the eye, except when the revalidated eye is merely held.
    if (result.Candidate != CameraCollisionCandidate::HeldPose)
    {
        CHECK(scene.GetSegmentClearance(trace.Incoming.Pivot, eye) >= guard - CLEARANCE_TOLERANCE);
    }
    // A continuous publication travelled a clear path from the last accepted eye.
    if (previousEyeOrNull != nullptr && trace.CutReason == CameraCutReason::None)
    {
        CHECK(scene.GetSegmentClearance(*previousEyeOrNull, eye) >= guard - CLEARANCE_TOLERANCE);
    }
    CHECK(result.QueryCount <= MAX_CAMERA_COLLISION_QUERIES);
}

// --- Chase route ------------------------------------------------------------------------------------------------

constexpr uint32 ROUTE_TICKS = 240;
constexpr uint32 CORNER_TICK = 90;
constexpr uint32 TURN_TICKS = 30;
constexpr float64 SUBJECT_SPEED = 3.0;
constexpr float32 CHASE_PITCH = -0.2F;
constexpr float64 BLOCKER_Z = -2.0;
/// The blocker enters from the right wall and crosses toward -X, into the boom that swings right at the corner.
constexpr float64 BLOCKER_START_X = 1.3;
constexpr float64 BLOCKER_VELOCITY_X = -1.5;
constexpr math::Vector3d BLOCKER_HALF_EXTENTS{0.15, 2.5, 0.15};
constexpr float64 STATIC_BLOCKER_X = 0.7;
constexpr uint64 BLOCKER = 99;
/// Start-time resolution of the arrival search, in seconds, and its number of steps (two seconds).
constexpr float64 START_SEARCH_SECONDS = 1.0e-3;
constexpr uint32 START_SEARCH_STEPS = 2000;
/// A publication within this many world units of the unobstructed control has regained its view.
constexpr float64 REGAINED_DISTANCE = 0.1;

/// Subject position and heading at every tick, simulated by the game side.
struct RoutePath final
{
    math::Vector3d Positions[ROUTE_TICKS]{};
    float32 Yaws[ROUTE_TICKS]{};
};

RoutePath MakeRoutePath()
{
    RoutePath path;
    math::Vector3d position{};
    for (uint32 tick = 0; tick < ROUTE_TICKS; ++tick)
    {
        const float64 turn =
            tick < CORNER_TICK ? 0.0 : math::Min(static_cast<float64>(tick - CORNER_TICK) / TURN_TICKS, 1.0);
        const float64 yaw = math::kHalfPi * turn;
        path.Yaws[tick] = static_cast<float32>(yaw);
        path.Positions[tick] = position;
        // Yaw zero walks along -Z; positive yaw turns left toward -X.
        position = position + math::Vector3d{-math::Sin(yaw), 0, -math::Cos(yaw)} * (SUBJECT_SPEED * TICK_SECONDS);
    }
    return path;
}

/// Thin corridor walls that turn left at the corner: the boom swings across the outer corner.
void AddCorridor(Scene& inoutScene, const RoutePath& path)
{
    const float64 exitZ = path.Positions[ROUTE_TICKS - 1].Z;
    constexpr float64 HALF_WIDTH = 1.5;
    constexpr float64 HALF_THICKNESS = 0.1;
    constexpr float64 HALF_HEIGHT = 3.0;
    constexpr float64 BACK_Z = 12.0;
    constexpr float64 FAR_X = -40.0;
    const auto addSlab = [&](float64 minimumX, float64 maximumX, float64 minimumZ, float64 maximumZ, uint64 binding) {
        inoutScene.Add({0.5 * (minimumX + maximumX), 1.0, 0.5 * (minimumZ + maximumZ)},
                       {0.5 * (maximumX - minimumX), HALF_HEIGHT, 0.5 * (maximumZ - minimumZ)},
                       binding);
    };
    // Right wall of the first corridor, running past the outer corner.
    addSlab(HALF_WIDTH, HALF_WIDTH + 2 * HALF_THICKNESS, exitZ - HALF_WIDTH - 2 * HALF_THICKNESS, BACK_Z, 10);
    // Left wall of the first corridor, ending at the inner corner.
    addSlab(-HALF_WIDTH - 2 * HALF_THICKNESS, -HALF_WIDTH, exitZ + HALF_WIDTH, BACK_Z, 11);
    // Far wall of the second corridor.
    addSlab(FAR_X, HALF_WIDTH + 2 * HALF_THICKNESS, exitZ - HALF_WIDTH - 2 * HALF_THICKNESS, exitZ - HALF_WIDTH, 12);
    // Near wall of the second corridor, from the inner corner.
    addSlab(FAR_X, -HALF_WIDTH, exitZ + HALF_WIDTH, exitZ + HALF_WIDTH + 2 * HALF_THICKNESS, 13);
}

enum class BlockerKind : ludus::foundation::uint8
{
    None,
    Static,
    Moving,
};

/// Blocker center at a tick for a blocker that starts moving `startSeconds` into the route.
math::Vector3d GetMovingBlockerCenter(uint32 tick, float64 startSeconds)
{
    const float64 elapsed = math::Max(static_cast<float64>(tick) * TICK_SECONDS - startSeconds, 0.0);
    return {BLOCKER_START_X + BLOCKER_VELOCITY_X * elapsed, 1.0, BLOCKER_Z};
}

/// Undamped nominal eye of the chase rig, from the same placement equation as the orbit recipe.
math::Vector3d GetNominalEye(const RoutePath& path, uint32 tick)
{
    CameraControlView control{ .Yaw = path.Yaws[tick], .Pitch = CHASE_PITCH };
    math::Quaternion look;
    REQUIRE(TryComputeControlOrientation(control, look) == CameraStatus::Success);
    const math::Vector3 offset = math::Rotate(look, {0.5F, 0, 4});
    return path.Positions[tick] + math::Vector3d{0, 1.5, 0} +
           math::Vector3d{static_cast<float64>(offset.X),
                          static_cast<float64>(offset.Y),
                          static_cast<float64>(offset.Z)};
}

/// First tick at which the moving blocker comes within the guard of the nominal boom, derived from the fixture
/// geometry alone (no camera solve).
uint32 FindNominalEntryTick(float64 startSeconds, const RoutePath& path, float64 guard)
{
    for (uint32 tick = 0; tick < ROUTE_TICKS; ++tick)
    {
        const Box blocker{ .Center = GetMovingBlockerCenter(tick, startSeconds), .HalfExtents = BLOCKER_HALF_EXTENTS };
        const math::Vector3d pivot = path.Positions[tick] + math::Vector3d{0, 1.5, 0};
        if (GetSegmentBoxDistance(pivot, GetNominalEye(path, tick), blocker) < guard)
        {
            return tick;
        }
    }
    return ROUTE_TICKS;
}

/// Measurements of one replay.
struct RouteRecord final
{
    math::Vector3d Eyes[ROUTE_TICKS]{};
    CameraCollisionCandidate Candidates[ROUTE_TICKS]{};
    uint32 FailedTicks = 0;
    uint32 Cuts = 0;
    uint32 CandidateSwitches = 0;
    uint32 FirstBlockerTick = ROUTE_TICKS;
    uint32 LastBlockerTick = 0;
    float64 LargestStep = 0;
    usize Queries = 0;
    usize PeakQueries = 0;
    uint32 Waypoints = 0;
};

RouteRecord ReplayRoute(const RoutePath& path, BlockerKind kind, float64 startSeconds, bool shouldTryDetour = true)
{
    Scene scene;
    AddCorridor(scene, path);
    usize blocker = 0;
    if (kind == BlockerKind::Static)
    {
        blocker = scene.Add({STATIC_BLOCKER_X, 1.0, BLOCKER_Z}, BLOCKER_HALF_EXTENTS, BLOCKER);
    }
    else if (kind == BlockerKind::Moving)
    {
        blocker = scene.Add(GetMovingBlockerCenter(0, startSeconds), BLOCKER_HALF_EXTENTS, BLOCKER);
    }
    CameraDirector director;
    CameraCollisionParameters parameters = MakeCollision();
    parameters.ShouldTryDetour = shouldTryDetour;
    REQUIRE(director.SetBaseRig(MakeChase(parameters)) == CameraStatus::Success);
    RouteRecord record;
    bool hasPrevious = false;
    math::Vector3d previous{};
    for (uint32 tick = 0; tick < ROUTE_TICKS; ++tick)
    {
        if (kind == BlockerKind::Moving)
        {
            scene.Move(blocker, GetMovingBlockerCenter(tick, startSeconds));
        }
        const CameraTargetSample targets[] = {{ .Position = path.Positions[tick], .BindingId = SUBJECT }};
        const CameraFrameInput frame
        {
            .PreviousTick = tick,
            .CurrentTick = tick + 1U,
            .PresentationSequence = tick,
            .DeltaSeconds = TICK_SECONDS,
            .Control = { .Yaw = path.Yaws[tick], .Pitch = CHASE_PITCH },
            .Targets = targets,
        };
        CameraSample sample;
        CameraDirectorTrace trace;
        const CameraStatus status = scene.Update(director, frame, tick + 1U, sample, trace);
        if (status != CameraStatus::Success)
        {
            ++record.FailedTicks;
            continue;
        }
        CAPTURE(tick);
        CheckSafety(scene, sample, trace, hasPrevious == true ? &previous : nullptr);
        record.Queries += trace.Collision.QueryCount;
        record.PeakQueries = math::Max(record.PeakQueries, trace.Collision.QueryCount);
        if (trace.Collision.Detour == CameraDetourOutcome::Waypoint)
        {
            ++record.Waypoints;
            CHECK(trace.CutReason == CameraCutReason::None);
            const math::Vector3d pivot = trace.Incoming.Pivot;
            const math::Vector3d proposed =
                pivot + (trace.Collision.DesiredEyeWorld - pivot) * trace.Collision.BoomScale;
            CHECK(scene.GetSegmentClearance(sample.Pose.Position, proposed) >=
                  trace.Collision.GuardRadius - CLEARANCE_TOLERANCE);
        }
        record.Eyes[tick] = sample.Pose.Position;
        record.Candidates[tick] = trace.Collision.Candidate;
        if (trace.CutReason == CameraCutReason::CollisionCorrection)
        {
            ++record.Cuts;
        }
        if (tick != 0 && record.Candidates[tick] != record.Candidates[tick - 1])
        {
            ++record.CandidateSwitches;
        }
        if (trace.Collision.BlockerId == BLOCKER)
        {
            record.FirstBlockerTick = math::Min(record.FirstBlockerTick, tick);
            record.LastBlockerTick = tick;
        }
        if (hasPrevious == true)
        {
            record.LargestStep = math::Max(record.LargestStep, math::Length(sample.Pose.Position - previous));
        }
        previous = sample.Pose.Position;
        hasPrevious = true;
    }
    return record;
}

/// Ticks after the blocker last constrained the eye until the replay is back within REGAINED_DISTANCE of the
/// control, or ROUTE_TICKS when it never returns.
uint32 MeasureRegainTicks(const RouteRecord& record, const RouteRecord& control)
{
    for (uint32 tick = record.LastBlockerTick; tick < ROUTE_TICKS; ++tick)
    {
        if (math::Length(record.Eyes[tick] - control.Eyes[tick]) <= REGAINED_DISTANCE)
        {
            return tick - record.LastBlockerTick;
        }
    }
    return ROUTE_TICKS;
}
} // namespace

TEST_CASE("A sliding door shortens the boom at once and a door over the eye cuts", "[camera][collision][physics]")
{
    Scene scene;
    constexpr uint64 DOOR = 5;
    // The door slides along X behind the subject, between it and the camera.
    const usize door = scene.Add({-4, 1, 2.5}, {1, 2, 0.1}, DOOR);
    CameraDirector director;
    REQUIRE(director.SetBaseRig(MakeChase(MakeCollision())) == CameraStatus::Success);
    const CameraTargetSample targets[] = {{ .Position = {0, 0, 0}, .BindingId = SUBJECT }};
    CameraFrameInput frame{ .DeltaSeconds = TICK_SECONDS, .Targets = targets };
    CameraSample sample;
    CameraDirectorTrace trace;
    REQUIRE(scene.Update(director, frame, 1, sample, trace) == CameraStatus::Success);
    CheckSafety(scene, sample, trace, nullptr);
    CHECK(trace.Collision.IsBoomCompressed == false);
    math::Vector3d previous = sample.Pose.Position;

    // Closed across the boom: the very same update is compressed in front of the door.
    scene.Move(door, {0, 1, 2.5});
    REQUIRE(scene.Update(director, frame, 2, sample, trace) == CameraStatus::Success);
    CheckSafety(scene, sample, trace, &previous);
    CHECK(trace.Collision.IsBoomCompressed == true);
    CHECK(trace.Collision.BlockerId == DOOR);
    CHECK(sample.Pose.Position.Z < 2.4 - trace.Collision.GuardRadius + CLEARANCE_TOLERANCE);
    previous = sample.Pose.Position;

    // Open again: recovery is damped, and the camera never jumps the whole way in one tick.
    scene.Move(door, {-4, 1, 2.5});
    REQUIRE(scene.Update(director, frame, 3, sample, trace) == CameraStatus::Success);
    CheckSafety(scene, sample, trace, &previous);
    CHECK(sample.Pose.Position.Z > previous.Z);
    CHECK(sample.Pose.Position.Z < trace.Collision.DesiredEyeWorld.Z);
    previous = sample.Pose.Position;

    // A door slammed onto the retained eye while the boom stays clear: the correction is a reported cut.
    scene.Move(door, {previous.X, 1, previous.Z});
    frame.Control.Yaw = 1.2F;
    const uint64 revision = sample.DiscontinuityRevision;
    REQUIRE(scene.Update(director, frame, 4, sample, trace) == CameraStatus::Success);
    CheckSafety(scene, sample, trace, nullptr);
    CHECK(trace.Collision.IsCut == true);
    CHECK(trace.CutReason == CameraCutReason::CollisionCorrection);
    CHECK(sample.DiscontinuityRevision == revision + 1);
}

TEST_CASE("Orbiting past a thin pillar never crosses it without a reported cut", "[camera][collision][physics]")
{
    Scene scene;
    scene.Add({0.5, 1, 2.2}, {0.1, 3, 0.1}, 7);
    scene.Add({-3, 1, 0}, {0.1, 3, 6}, 8);
    CameraDirector director;
    CameraCollisionParameters parameters = MakeCollision();
    parameters.MinimumBoomLength = 0;
    REQUIRE(director.SetBaseRig(MakeChase(parameters)) == CameraStatus::Success);
    const CameraTargetSample targets[] = {{ .Position = {0, 0, 0}, .BindingId = SUBJECT }};
    CameraFrameInput frame{ .DeltaSeconds = TICK_SECONDS, .Targets = targets };
    CameraSample sample;
    CameraDirectorTrace trace;
    bool hasPrevious = false;
    math::Vector3d previous{};
    uint32 constrained = 0;
    constexpr uint32 STEPS = 120;
    for (uint32 step = 0; step <= STEPS; ++step)
    {
        // Swing the control yaw from right to left and back past the pillar and toward the side wall.
        const float32 phase = static_cast<float32>(step) / static_cast<float32>(STEPS);
        frame.Control.Yaw = 1.4F * math::Sin(math::kTauF * phase) - 0.2F;
        frame.CurrentTick = step + 1U;
        REQUIRE(scene.Update(director, frame, step + 1U, sample, trace) == CameraStatus::Success);
        CAPTURE(step);
        CheckSafety(scene, sample, trace, hasPrevious == true ? &previous : nullptr);
        if (trace.Collision.IsBoomCompressed == true || trace.Collision.IsMovementBlocked == true)
        {
            ++constrained;
        }
        previous = sample.Pose.Position;
        hasPrevious = true;
    }
    CHECK(constrained > 0);
}

TEST_CASE("An obstructed anchor holds a revalidated eye and an enclosed subject has no valid pose",
          "[camera][collision][physics]")
{
    Scene scene;
    constexpr uint64 CAGE = 6;
    const usize cage = scene.Add({0, -20, 0}, {0.6, 0.6, 0.6}, CAGE);
    CameraDirector director;
    REQUIRE(director.SetBaseRig(MakeChase(MakeCollision())) == CameraStatus::Success);
    const CameraTargetSample targets[] = {{ .Position = {0, 0, 0}, .BindingId = SUBJECT }};
    CameraFrameInput frame{ .DeltaSeconds = TICK_SECONDS, .Targets = targets };
    CameraSample sample;
    CameraDirectorTrace trace;
    REQUIRE(scene.Update(director, frame, 1, sample, trace) == CameraStatus::Success);
    const CameraSample accepted = sample;

    // A crate lands on the subject's chest: every candidate starts inside it, so the safe eye is held.
    scene.Move(cage, {0, 1.5, 0});
    REQUIRE(scene.Update(director, frame, 2, sample, trace) == CameraStatus::Success);
    CheckSafety(scene, sample, trace, nullptr);
    CHECK(trace.Collision.Candidate == CameraCollisionCandidate::HeldPose);
    CHECK(trace.Collision.IsAnchorObstructed == true);
    CHECK(sample.Pose.Position == accepted.Pose.Position);
    const CameraSample held = sample;

    // The subject is enclosed and the held eye is inside too: no valid pose, output and publication preserved.
    Scene enclosed;
    enclosed.Add({0, 1.5, 2}, {8, 8, 8}, CAGE);
    CameraSample untouched = held;
    CHECK(enclosed.Update(director, frame, 3, untouched, trace) == CameraStatus::NoValidPose);
    CHECK(untouched == held);
    CHECK(director.GetPublished() == held);

    // Back in the open scene the next accepted update re-primes with a recovery cut.
    scene.Move(cage, {0, -20, 0});
    REQUIRE(scene.Update(director, frame, 4, sample, trace) == CameraStatus::Success);
    CHECK(trace.CutReason == CameraCutReason::Recovery);
    CHECK(sample.DiscontinuityRevision == held.DiscontinuityRevision + 1);
}

TEST_CASE("Chase camera rounds a corner past static and moving blockers", "[camera][collision][physics][route]")
{
    const RoutePath path = MakeRoutePath();
    float64 guard = 0;
    REQUIRE(TryComputeCameraGuardRadius(MakeLens(), ASPECT, MakeCollision(), guard) == CameraStatus::Success);

    const RouteRecord control = ReplayRoute(path, BlockerKind::None, 0);
    CHECK(control.FailedTicks == 0);
    CHECK(control.Cuts == 0);
    CHECK(control.FirstBlockerTick == ROUTE_TICKS);

    const RouteRecord localFixed = ReplayRoute(path, BlockerKind::Static, 0, false);
    const RouteRecord fixed = ReplayRoute(path, BlockerKind::Static, 0);
    REQUIRE(localFixed.FailedTicks == 0);
    CHECK(fixed.Cuts <= localFixed.Cuts);
    CHECK(fixed.LargestStep <= localFixed.LargestStep);
    CHECK(fixed.FailedTicks == 0);
    CHECK(fixed.FirstBlockerTick < ROUTE_TICKS);
    const uint32 fixedRegain = MeasureRegainTicks(fixed, control);
    CAPTURE(fixed.FirstBlockerTick,
            fixed.LastBlockerTick,
            fixed.Cuts,
            fixed.CandidateSwitches,
            fixed.LargestStep,
            fixedRegain);
    CHECK(fixedRegain <= 60);
    const uint32 localFixedRegain = MeasureRegainTicks(localFixed, control);
    SUCCEED("static local last " << localFixed.LastBlockerTick << " cuts " << localFixed.Cuts << " step "
                                 << localFixed.LargestStep << " regain " << localFixedRegain << " queries "
                                 << localFixed.Queries);

    // Blocker start ticks whose nominal boom entry is one tick before, at and one tick after the corner tick,
    // derived from geometry alone.
    const uint32 targets[] = {CORNER_TICK - 1, CORNER_TICK, CORNER_TICK + 1};
    for (const uint32 target : targets)
    {
        // Scan start times in steps much finer than a tick; entry moves later as the start moves later.
        float64 startSeconds = -1;
        for (uint32 step = 0; step < START_SEARCH_STEPS && startSeconds < 0; ++step)
        {
            const float64 candidate = static_cast<float64>(step) * START_SEARCH_SECONDS;
            if (FindNominalEntryTick(candidate, path, guard) == target)
            {
                startSeconds = candidate;
            }
        }
        REQUIRE(startSeconds >= 0);
        const RouteRecord local = ReplayRoute(path, BlockerKind::Moving, startSeconds, false);
        const RouteRecord moving = ReplayRoute(path, BlockerKind::Moving, startSeconds);
        const uint32 regain = MeasureRegainTicks(moving, control);
        CAPTURE(target,
                startSeconds,
                moving.FirstBlockerTick,
                moving.LastBlockerTick,
                moving.Cuts,
                moving.CandidateSwitches,
                moving.LargestStep,
                regain,
                moving.FailedTicks);
        CHECK(moving.FailedTicks == 0);
        CHECK(moving.FirstBlockerTick < ROUTE_TICKS);
        CHECK(moving.FirstBlockerTick >= target - 1);
        REQUIRE(local.FailedTicks == 0);
        CHECK(local.Waypoints == 0);
        CHECK(moving.Waypoints > 0);
        CHECK(moving.CandidateSwitches == 0);
        CHECK(moving.Cuts < local.Cuts);
        CHECK(moving.LargestStep <= local.LargestStep);
        CHECK(regain <= 5);
        // Record the measurements in the -s report.
        SUCCEED("arrival " << target << " start " << startSeconds << " first " << moving.FirstBlockerTick << " last "
                           << moving.LastBlockerTick << " cuts " << moving.Cuts << " switches "
                           << moving.CandidateSwitches << " largest step " << moving.LargestStep << " regain " << regain
                           << " queries " << moving.Queries << " peak " << moving.PeakQueries << " waypoints "
                           << moving.Waypoints << " local cuts " << local.Cuts << " step " << local.LargestStep
                           << " regain " << MeasureRegainTicks(local, control) << " queries " << local.Queries
                           << " peak " << local.PeakQueries);

        // Replays at fixed ticks reproduce the same accepted eyes exactly.
        const RouteRecord replay = ReplayRoute(path, BlockerKind::Moving, startSeconds);
        CHECK(replay.Queries == moving.Queries);
        CHECK(replay.Cuts == moving.Cuts);
        CHECK(replay.FailedTicks == 0);
        for (uint32 tick = 0; tick < ROUTE_TICKS; ++tick)
        {
            CHECK(replay.Eyes[tick] == moving.Eyes[tick]);
        }
    }
    SUCCEED("control cuts " << control.Cuts << " switches " << control.CandidateSwitches << " largest step "
                            << control.LargestStep << "; static first " << fixed.FirstBlockerTick << " last "
                            << fixed.LastBlockerTick << " cuts " << fixed.Cuts << " switches "
                            << fixed.CandidateSwitches << " largest step " << fixed.LargestStep << " regain "
                            << fixedRegain << " control queries " << control.Queries << " peak " << control.PeakQueries
                            << " static queries " << fixed.Queries << " peak " << fixed.PeakQueries);
}

TEST_CASE("A clear corridor endpoint needs a reachable route", "[camera][collision][physics][corridor]")
{
    // The right wall protrudes across the eye's straight path. Extending the left wall past the bend
    // blocks only the return leg. These marks are fixed independently of the solver's output.
    constexpr math::Vector3d START{1.5, 1.5, 0};
    constexpr math::Vector3d MARK{1.1, 1.5, 1.05};
    constexpr math::Vector3d GOAL{1.5, 1.5, 1.25};
    constexpr math::Vector3d PIVOT{0, 1.5, 0};
    constexpr uint32 OBSERVATION_TICKS = 4;
    constexpr usize OPTION_COUNT = 2;
    constexpr ludus::foundation::StaticArray<bool, OPTION_COUNT> OPTIONS{{false, true}};
    for (const bool isBlocked : OPTIONS)
    {
        Scene scene;
        scene.Add({-0.5, 1, 0}, {0.1, 2, 3}, 1);
        scene.Add({2, 1, 0}, {0.1, 2, 3}, 2);
        scene.Add({1.75, 1, 0.825}, {0.27, 2, 0.025}, BLOCKER);
        if (isBlocked == true)
        {
            scene.Add({0.4, 1, 1.3}, {0.81, 2, 0.01}, 3);
        }
        float64 guard = 0;
        REQUIRE(TryComputeCameraGuardRadius(MakeLens(), ASPECT, MakeCollision(), guard) == CameraStatus::Success);
        REQUIRE(scene.GetPointClearance(GOAL) > guard);
        REQUIRE(scene.GetSegmentClearance(PIVOT, GOAL) > guard);
        REQUIRE(scene.GetSegmentClearance(START, GOAL) < guard);
        REQUIRE(scene.GetSegmentClearance(PIVOT, MARK) > guard);
        REQUIRE(scene.GetSegmentClearance(START, MARK) > guard);
        REQUIRE((scene.GetSegmentClearance(MARK, GOAL) < guard) == isBlocked);

        for (const bool shouldTryDetour : OPTIONS)
        {
            CAPTURE(isBlocked, shouldTryDetour);
            CameraDirector director;
            CameraRigRequest rig = MakeChase(MakeCollision());
            rig.Definition.Orbit.ShoulderOffset.X = 1.5F;
            rig.Definition.Orbit.ArmLength = 1.25F;
            rig.Definition.Collision.ShouldTryDetour = shouldTryDetour;
            REQUIRE(director.SetBaseRig(rig) == CameraStatus::Success);
            CameraTargetSample targets[] = {{ .Position = {0, 0, -1.25}, .BindingId = SUBJECT }};
            CameraFrameInput frame{ .DeltaSeconds = TICK_SECONDS, .Targets = targets };
            CameraSample sample;
            CameraDirectorTrace trace;
            REQUIRE(scene.Update(director, frame, 1, sample, trace) == CameraStatus::Success);
            CheckSafety(scene, sample, trace, nullptr);
            REQUIRE(sample.Pose.Position == START);
            targets[0].Position.Z = 0;
            uint32 lostTicks = 0;
            uint32 recoveryTick = 0;
            usize queries = 0;
            for (uint32 tick = 1; tick <= OBSERVATION_TICKS; ++tick)
            {
                CAPTURE(tick);
                const math::Vector3d previous = sample.Pose.Position;
                frame.CurrentTick = tick + 1;
                REQUIRE(scene.Update(director, frame, tick + 1, sample, trace) == CameraStatus::Success);
                CheckSafety(scene, sample, trace, &previous);
                REQUIRE(trace.CutReason == CameraCutReason::None);
                REQUIRE(trace.Collision.DesiredEyeWorld == GOAL);
                queries += trace.Collision.QueryCount;
                if (math::Distance(sample.Pose.Position, GOAL) > REGAINED_DISTANCE)
                {
                    ++lostTicks;
                }
                else if (recoveryTick == 0)
                {
                    recoveryTick = tick;
                }
                if (shouldTryDetour == false || isBlocked == true)
                {
                    CameraDetourOutcome expected = CameraDetourOutcome::NotTried;
                    if (shouldTryDetour == true)
                    {
                        expected =
                            tick == 1 ? CameraDetourOutcome::SecondLegBlocked : CameraDetourOutcome::FirstLegBlocked;
                    }
                    CHECK(trace.Collision.Detour == expected);
                    CHECK(trace.Collision.IsMovementBlocked == true);
                    CHECK(trace.Collision.BlockerId == BLOCKER);
                    CHECK(sample.Pose.Position.Z < MARK.Z);
                }
                else if (tick == 1)
                {
                    CHECK(trace.Collision.Detour == CameraDetourOutcome::Waypoint);
                    CHECK(math::Distance(sample.Pose.Position, MARK) < CLEARANCE_TOLERANCE);
                    CHECK(trace.Collision.QueryCount == 6);
                }
                else
                {
                    CHECK(trace.Collision.Detour == CameraDetourOutcome::NotTried);
                    CHECK(sample.Pose.Position == GOAL);
                }
            }
            const bool canRecover = shouldTryDetour == true && isBlocked == false;
            CHECK(recoveryTick == (canRecover == true ? 2U : 0U));
            CHECK(lostTicks == (canRecover == true ? 1U : OBSERVATION_TICKS));
            SUCCEED("corridor detour " << shouldTryDetour << " blocked " << isBlocked << " recovery tick "
                                       << recoveryTick << " lost ticks " << lostTicks << " queries " << queries);
            if (isBlocked == true && shouldTryDetour == true)
            {
                // No candidate or held eye survives. Keep the drawable publication and report the failure.
                const CameraSample drawable = sample;
                Scene enclosed;
                enclosed.Add({0, 1, 0}, {3, 3, 3}, 4);
                CHECK(enclosed.Update(director, frame, OBSERVATION_TICKS + 2, sample, trace) ==
                      CameraStatus::NoValidPose);
                CHECK(sample == drawable);
                CHECK(director.GetPublished() == drawable);
            }
        }
    }
}

// --- Target visibility on the chase route -----------------------------------------------------------------------

namespace
{
constexpr float64 VISIBILITY_PIVOT_HEIGHT = 1.4;
constexpr float64 VISIBILITY_SHOULDER = 0.8;
constexpr math::Vector3d HEAD_OFFSET{0, 1.8, 0};
constexpr float32 HEAD_RADIUS = 0.13F;
constexpr float32 HEAD_WEIGHT = 0.4F;
constexpr math::Vector3d TORSO_OFFSET{0, 0.9, 0};
constexpr float32 TORSO_RADIUS = 0.3F;
constexpr float32 TORSO_WEIGHT = 0.6F;
/// Middle of the head-to-hip silhouette: the point a single-ray test would use.
constexpr math::Vector3d BODY_CENTER_OFFSET{0, 1.265, 0};
constexpr float64 VISIBLE_TARGET = 0.75;

/// The occluder keeps pace with the subject one unit behind it. It slides below the boom in front of the torso,
/// rises through the boom until it covers the head instead, and leaves before the corner.
constexpr uint64 OCCLUDER = 77;
constexpr math::Vector3d OCCLUDER_HALF_EXTENTS{0.5, 0.35, 0.1};
constexpr float64 OCCLUDER_COVER_X = 0.5;
constexpr float64 OCCLUDER_OPEN_X = 1.6;
constexpr float64 OCCLUDER_LOW_Y = 1.02;
constexpr float64 OCCLUDER_HIGH_Y = 2.185;
constexpr float64 OCCLUDER_BEHIND = 1.0;
constexpr uint32 OCCLUDER_ENTER_TICK = 15;
constexpr uint32 OCCLUDER_LOW_TICK = 25;
constexpr uint32 OCCLUDER_RISE_TICK = 40;
constexpr uint32 OCCLUDER_HIGH_TICK = 55;
constexpr uint32 OCCLUDER_LEAVE_TICK = 75;
constexpr uint32 OCCLUDER_GONE_TICK = 85;

float64 Ramp(uint32 tick, uint32 first, uint32 last)
{
    return math::Clamp((static_cast<float64>(tick) - static_cast<float64>(first)) / static_cast<float64>(last - first),
                       0.0,
                       1.0);
}

math::Vector3d GetOccluderCenter(const RoutePath& path, uint32 tick)
{
    if (tick >= OCCLUDER_GONE_TICK)
    {
        return {0, 50, 0};
    }
    const float64 cover =
        Ramp(tick, OCCLUDER_ENTER_TICK, OCCLUDER_LOW_TICK) - Ramp(tick, OCCLUDER_LEAVE_TICK, OCCLUDER_GONE_TICK);
    const float64 rise = Ramp(tick, OCCLUDER_RISE_TICK, OCCLUDER_HIGH_TICK);
    return path.Positions[tick] + math::Vector3d{OCCLUDER_OPEN_X + (OCCLUDER_COVER_X - OCCLUDER_OPEN_X) * cover,
                                                 OCCLUDER_LOW_Y + (OCCLUDER_HIGH_Y - OCCLUDER_LOW_Y) * rise,
                                                 OCCLUDER_BEHIND};
}

/// Slab test of a segment against a box, independent of the collision backend.
bool HasSegmentHit(math::Vector3d start, math::Vector3d end, const Box& box)
{
    const math::Vector3d minimum = box.Center - box.HalfExtents;
    const math::Vector3d maximum = box.Center + box.HalfExtents;
    const math::Vector3d delta = end - start;
    const float64 starts[] = {start.X, start.Y, start.Z};
    const float64 deltas[] = {delta.X, delta.Y, delta.Z};
    const float64 lows[] = {minimum.X, minimum.Y, minimum.Z};
    const float64 highs[] = {maximum.X, maximum.Y, maximum.Z};
    float64 entry = 0;
    float64 exit = 1;
    for (usize axis = 0; axis < 3; ++axis)
    {
        if (deltas[axis] == 0)
        {
            if (starts[axis] < lows[axis] || starts[axis] > highs[axis])
            {
                return false;
            }
            continue;
        }
        const float64 first = (lows[axis] - starts[axis]) / deltas[axis];
        const float64 second = (highs[axis] - starts[axis]) / deltas[axis];
        entry = math::Max(entry, math::Min(first, second));
        exit = math::Min(exit, math::Max(first, second));
    }
    return entry <= exit;
}

bool IsSegmentClear(const Scene& scene, math::Vector3d start, math::Vector3d end)
{
    for (usize index = 0; index < scene.GetCount(); ++index)
    {
        if (HasSegmentHit(start, end, scene.Get(index)) == true)
        {
            return false;
        }
    }
    return true;
}

/// Unoccluded area fraction of a sphere's silhouette seen from an eye. The silhouette is the exact tangent circle,
/// sampled on a dense grid of cell centers.
float64 MeasureSilhouette(const Scene& scene, math::Vector3d eye, math::Vector3d center, float64 radius)
{
    constexpr uint32 RESOLUTION = 64;
    const math::Vector3d toEye = eye - center;
    const float64 distance = math::Length(toEye);
    const math::Vector3d normal = toEye * (1.0 / distance);
    const math::Vector3d circleCenter = center + normal * (radius * radius / distance);
    const float64 circleRadius = radius * math::Sqrt(1.0 - radius * radius / (distance * distance));
    const math::Vector3d sideways = math::Cross({0, 1, 0}, normal);
    const math::Vector3d right = sideways * (1.0 / math::Length(sideways));
    const math::Vector3d up = math::Cross(normal, right);
    uint32 covered = 0;
    uint32 total = 0;
    for (uint32 row = 0; row < RESOLUTION; ++row)
    {
        for (uint32 column = 0; column < RESOLUTION; ++column)
        {
            const float64 x = (2.0 * column + 1.0) / RESOLUTION - 1.0;
            const float64 y = (2.0 * row + 1.0) / RESOLUTION - 1.0;
            if (x * x + y * y > 1)
            {
                continue;
            }
            ++total;
            const math::Vector3d point = circleCenter + right * (x * circleRadius) + up * (y * circleRadius);
            covered += IsSegmentClear(scene, eye, point) == true ? 0U : 1U;
        }
    }
    return 1.0 - static_cast<float64>(covered) / total;
}

/// Oracle visible area of the subject's regions from one eye.
struct BodyCoverage final
{
    float64 Head = 0;
    float64 Torso = 0;
    float64 Weighted = 0;
};

BodyCoverage MeasureBody(const Scene& scene, math::Vector3d eye, math::Vector3d subject)
{
    BodyCoverage coverage
    {
        .Head = MeasureSilhouette(scene, eye, subject + HEAD_OFFSET, static_cast<float64>(HEAD_RADIUS)),
        .Torso = MeasureSilhouette(scene, eye, subject + TORSO_OFFSET, static_cast<float64>(TORSO_RADIUS)),
    };
    coverage.Weighted =
        coverage.Head * static_cast<float64>(HEAD_WEIGHT) + coverage.Torso * static_cast<float64>(TORSO_WEIGHT);
    return coverage;
}

enum class ProbeKind : ludus::foundation::uint8
{
    CenterRay,
    Regions,
};

/// Measurements of one visibility replay. Oracle values are judged at the accepted eye.
struct VisibilityRecord final
{
    math::Vector3d Eyes[ROUTE_TICKS]{};
    uint32 FalseVisible = 0;
    uint32 FalseHidden = 0;
    uint32 BelowTicks = 0;
    uint32 LongestBelowTicks = 0;
    uint32 Switches = 0;
    uint32 Cuts = 0;
    uint32 ExhaustedTicks = 0;
    usize Casts = 0;
    usize PeakCasts = 0;
    usize Queries = 0;
    usize PeakQueries = 0;
    float64 LargestStep = 0;
    float64 LargestError = 0;
};

CameraRigRequest MakeVisibilityChase(const CameraVisibilityParameters& visibility)
{
    CameraCollisionParameters parameters = MakeCollision();
    parameters.Visibility = visibility;
    CameraRigRequest request = MakeChase(parameters);
    request.Definition.Orbit.PivotOffset = {0, static_cast<float32>(VISIBILITY_PIVOT_HEIGHT), 0};
    request.Definition.Orbit.ShoulderOffset = {static_cast<float32>(VISIBILITY_SHOULDER), 0, 0};
    return request;
}

VisibilityRecord ReplayVisibility(const RoutePath& path, ProbeKind kind, const CameraVisibilityParameters& parameters)
{
    Scene scene;
    AddCorridor(scene, path);
    const usize occluder = scene.Add(GetOccluderCenter(path, 0), OCCLUDER_HALF_EXTENTS, OCCLUDER);
    CameraDirector director;
    REQUIRE(director.SetBaseRig(MakeVisibilityChase(parameters)) == CameraStatus::Success);
    VisibilityRecord record;
    CameraCollisionCandidate previousCandidate = CameraCollisionCandidate::Desired;
    uint32 belowRun = 0;
    for (uint32 tick = 0; tick < ROUTE_TICKS; ++tick)
    {
        CAPTURE(tick, parameters.MaximumCasts, kind == ProbeKind::Regions);
        scene.Move(occluder, GetOccluderCenter(path, tick));
        const math::Vector3d subject = path.Positions[tick];
        const CameraVisibilityTarget regions[] = {
            { .CenterWorld = subject + HEAD_OFFSET, .Radius = HEAD_RADIUS, .Weight = HEAD_WEIGHT },
            { .CenterWorld = subject + TORSO_OFFSET, .Radius = TORSO_RADIUS, .Weight = TORSO_WEIGHT },
        };
        const CameraVisibilityTarget center[] = {{ .CenterWorld = subject + BODY_CENTER_OFFSET }};
        const CameraTargetSample targets[] = {{ .Position = subject, .BindingId = SUBJECT }};
        CameraFrameInput frame
        {
            .PreviousTick = tick,
            .CurrentTick = tick + 1U,
            .PresentationSequence = tick,
            .DeltaSeconds = TICK_SECONDS,
            .Control = { .Yaw = path.Yaws[tick], .Pitch = CHASE_PITCH },
            .Targets = targets,
            .VisibilityTargets = center,
        };
        if (kind == ProbeKind::Regions)
        {
            frame.VisibilityTargets = regions;
        }
        CameraSample sample;
        CameraDirectorTrace trace;
        REQUIRE(scene.Update(director, frame, tick + 1U, sample, trace) == CameraStatus::Success);
        const math::Vector3d eye = sample.Pose.Position;
        // Clearance stays authoritative on every tick, including while the occluder crosses the boom.
        CheckSafety(scene, sample, trace, tick == 0 ? nullptr : &record.Eyes[tick - 1]);

        const CameraVisibilityTrace& visibility = trace.Collision.Visibility;
        CHECK(visibility.CastCount <= parameters.MaximumCasts);
        const float64 oracle = MeasureBody(scene, eye, subject).Weighted;
        const bool isOracleMet = oracle >= VISIBLE_TARGET;
        record.FalseVisible += visibility.IsTargetMet == true && isOracleMet == false ? 1U : 0U;
        record.FalseHidden += visibility.IsTargetMet == false && isOracleMet == true ? 1U : 0U;
        if (visibility.Status == CameraVisibilityStatus::Complete)
        {
            record.LargestError = math::Max(record.LargestError, math::Abs(visibility.VisibleWeight - oracle));
        }
        else
        {
            CHECK(visibility.Status == CameraVisibilityStatus::Exhausted);
            ++record.ExhaustedTicks;
        }
        belowRun = isOracleMet == true ? 0U : belowRun + 1U;
        record.BelowTicks += isOracleMet == true ? 0U : 1U;
        record.LongestBelowTicks = math::Max(record.LongestBelowTicks, belowRun);
        record.Switches += tick != 0 && trace.Collision.Candidate != previousCandidate ? 1U : 0U;
        record.Cuts += trace.CutReason == CameraCutReason::CollisionCorrection ? 1U : 0U;
        record.Casts += visibility.CastCount;
        record.PeakCasts = math::Max(record.PeakCasts, visibility.CastCount);
        record.Queries += trace.Collision.QueryCount;
        record.PeakQueries = math::Max(record.PeakQueries, trace.Collision.QueryCount);
        if (tick != 0)
        {
            record.LargestStep = math::Max(record.LargestStep, math::Distance(eye, record.Eyes[tick - 1]));
        }
        previousCandidate = trace.Collision.Candidate;
        record.Eyes[tick] = eye;
    }
    return record;
}

/// Nominal eye of the visibility rig on the straight part of the route, with the shoulder on the given side.
math::Vector3d GetShoulderEye(math::Vector3d subject, float64 shoulder)
{
    const math::Vector3d arm{shoulder,
                             -4 * math::Sin(static_cast<float64>(CHASE_PITCH)),
                             4 * math::Cos(static_cast<float64>(CHASE_PITCH))};
    return subject + math::Vector3d{0, VISIBILITY_PIVOT_HEIGHT, 0} + arm;
}
} // namespace

TEST_CASE("Two safe shoulders share a center-ray verdict but not a visible area", "[camera][visibility][physics]")
{
    const RoutePath path = MakeRoutePath();
    Scene scene;
    AddCorridor(scene, path);
    const usize occluder = scene.Add(GetOccluderCenter(path, 0), OCCLUDER_HALF_EXTENTS, OCCLUDER);
    constexpr float64 GUARD = 0.2;
    for (const uint32 tick : {OCCLUDER_LOW_TICK, OCCLUDER_HIGH_TICK})
    {
        CAPTURE(tick);
        scene.Move(occluder, GetOccluderCenter(path, tick));
        const math::Vector3d subject = path.Positions[tick];
        const math::Vector3d pivot = subject + math::Vector3d{0, VISIBILITY_PIVOT_HEIGHT, 0};
        const math::Vector3d right = GetShoulderEye(subject, VISIBILITY_SHOULDER);
        const math::Vector3d left = GetShoulderEye(subject, -VISIBILITY_SHOULDER);
        CHECK(scene.GetSegmentClearance(pivot, right) >= GUARD);
        CHECK(scene.GetSegmentClearance(pivot, left) >= GUARD);
        CHECK(IsSegmentClear(scene, right, subject + BODY_CENTER_OFFSET) == true);
        CHECK(IsSegmentClear(scene, left, subject + BODY_CENTER_OFFSET) == true);
        const BodyCoverage hidden = MeasureBody(scene, right, subject);
        const BodyCoverage open = MeasureBody(scene, left, subject);
        CHECK(open.Weighted > 0.95);
        CHECK(hidden.Weighted < VISIBLE_TARGET);
        // Low hides the torso and leaves the head; high reverses the regions.
        const bool isLow = tick == OCCLUDER_LOW_TICK;
        CHECK((isLow == true ? hidden.Head : hidden.Torso) == 1);
        CHECK((isLow == true ? hidden.Torso : hidden.Head) < 0.25);
        SUCCEED("tick " << tick << " right head " << hidden.Head << " torso " << hidden.Torso << " weighted "
                        << hidden.Weighted << " left weighted " << open.Weighted);
    }
}

TEST_CASE("Weighted probes recover a body that a center ray reports visible", "[camera][visibility][physics][route]")
{
    const RoutePath path = MakeRoutePath();
    // Enough for the base eye of the two regions but not for a second eye.
    constexpr uint32 BASE_CASTS = 12;
    const CameraVisibilityParameters complete{ .IsEnabled = true };
    // Costs that hold the controlled shot while only the head is hidden.
    const CameraVisibilityParameters reluctant
    {
        .IsEnabled = true,
        .Costs = { .Composition = 0.5F, .ControlDeviation = 0.25F, .Travel = 0.25F },
    };
    const VisibilityRecord center = ReplayVisibility(path, ProbeKind::CenterRay, complete);
    const VisibilityRecord regions = ReplayVisibility(path, ProbeKind::Regions, complete);
    const VisibilityRecord limited =
        ReplayVisibility(path, ProbeKind::Regions, { .IsEnabled = true, .MaximumCasts = BASE_CASTS });
    const VisibilityRecord held = ReplayVisibility(path, ProbeKind::Regions, reluctant);
    const VisibilityRecord repeated = ReplayVisibility(path, ProbeKind::Regions, complete);
    const auto report = [](const char* name, const VisibilityRecord& record) {
        SUCCEED(name << ": false visible " << record.FalseVisible << " false hidden " << record.FalseHidden
                     << " below ticks " << record.BelowTicks << " longest " << record.LongestBelowTicks << " switches "
                     << record.Switches << " cuts " << record.Cuts << " exhausted " << record.ExhaustedTicks
                     << " casts " << record.Casts << " (" << record.PeakCasts << ") queries " << record.Queries << " ("
                     << record.PeakQueries << ") largest step " << record.LargestStep << " largest error "
                     << record.LargestError);
    };
    report("center ray", center);
    report("regions", regions);
    report("limited", limited);
    report("reluctant", held);
    for (uint32 tick = 0; tick < ROUTE_TICKS; ++tick)
    {
        CHECK(repeated.Eyes[tick] == regions.Eyes[tick]);
    }
    CHECK(regions.FalseVisible < center.FalseVisible);
    CHECK(regions.BelowTicks < center.BelowTicks);
    CHECK(regions.LongestBelowTicks < center.LongestBelowTicks);
    // Region probes track the occluded area; the center ray does not notice either region.
    CHECK(regions.LargestError < 0.25);
    CHECK(center.FalseVisible == center.BelowTicks);
    // Higher costs trade visible weight for the controlled shot without changing what is measured.
    CHECK(held.FalseVisible < center.FalseVisible);
    CHECK(held.BelowTicks > regions.BelowTicks);
    CHECK(limited.ExhaustedTicks > 0);
    CHECK(limited.PeakCasts <= BASE_CASTS);
}

TEST_CASE("A tracked shot at ten times the motion never crosses a wall, far from or near the World origin")
{
    for (const float64 origin : {0.0, 5.0e4})
    {
        CAPTURE(origin);
        // A 10 x 10 room with a pillar, crossed by an operator who keeps to a 2 m square.
        Scene scene;
        scene.Add({origin + 5.5, 0, 0}, {0.5, 3, 6}, 1);
        scene.Add({origin - 5.5, 0, 0}, {0.5, 3, 6}, 2);
        scene.Add({origin, 0, 5.5}, {6, 3, 0.5}, 3);
        scene.Add({origin, 0, -5.5}, {6, 3, 0.5}, 4);
        scene.Add({origin + 2, 0, -2}, {0.5, 3, 0.5}, 5);

        CameraSample tracked{ .Pose = { .Position = {origin, 0, 0} }, .Lens = MakeLens() };
        TrackedShot shot;
        REQUIRE(shot.Start(tracked, 0) == CameraStatus::Success);
        REQUIRE(shot.SetMotion({ .Scale = 10, .IsCollisionEnabled = true }) == CameraStatus::Success);
        float64 radius = 0;
        REQUIRE(TryComputeCameraGuardRadius(tracked.Lens, ASPECT, {}, radius) == CameraStatus::Success);

        constexpr uint32 TICKS = 1200;
        constexpr uint64 TICK_US = 16667;
        math::Vector3d previous = tracked.Pose.Position;
        uint32 blockedTicks = 0;
        for (uint32 tick = 1; tick <= TICKS; ++tick)
        {
            const float64 time = static_cast<float64>(tick) * TICK_SECONDS;
            tracked.Pose.Position = {origin + math::Sin(1.3 * time), 0, math::Sin(1.9 * time)};
            CameraSample view;
            REQUIRE(scene.Evaluate(shot, tracked, tick * TICK_US, view) == CameraStatus::Success);
            CAPTURE(tick, view.Pose.Position.X - origin, view.Pose.Position.Z);
            REQUIRE(scene.GetSegmentClearance(previous, view.Pose.Position) >= radius - CLEARANCE_TOLERANCE);
            blockedTicks += shot.GetContact() == ShotContact::Blocked ? 1U : 0U;
            previous = view.Pose.Position;
        }
        CHECK(blockedTicks > TICKS / 10);
        CHECK(blockedTicks < TICKS);
    }
}
