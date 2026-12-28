// Installed-SDK replay of the C2 visibility route: the corridor, corner and occluder schedule of
// ludus_gameplay_camera_physics_tests at the same fixed 60 Hz ticks, through exported targets only. A silhouette
// oracle built from the known boxes judges a center ray and weighted head and torso probes.
//
// Thanks to Marc Christie and Patrick Olivier, "Camera Control in Computer Graphics: Models, Techniques and
// Applications", SIGGRAPH Asia 2009 course, Part V, slides 107-110; see
// docs/architecture/camera-systems-gems-review.md#c2-target-visibility-probes.

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/collision.hpp>
#include <ludus/gameplay/camera/director.hpp>
#include <ludus/gameplay/camera/evaluation.hpp>
#include <ludus/gameplay/camera/physics/collision_world_queries.hpp>
#include <ludus/gameplay/camera/visibility.hpp>
#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/collision/geometry_store.h>

namespace
{
namespace camera = ludus::gameplay::camera;
namespace collision = ludus::physics::collision;
namespace math = ludus::foundation::math;
using ludus::foundation::BorrowedView;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::StaticArray;
using ludus::foundation::uint32;
using ludus::foundation::uint64;
using ludus::foundation::usize;

constexpr uint64 SUBJECT = 1;
constexpr uint32 ROUTE_TICKS = 240;
constexpr uint32 CORNER_TICK = 90;
constexpr float64 TURN_TICKS = 30;
constexpr float64 TICK_SECONDS = 1.0 / 60.0;
constexpr float64 STEP_LENGTH = 3.0 * TICK_SECONDS;
constexpr float32 CHASE_PITCH = -0.2F;
constexpr float32 VERTICAL_FOV = 1.2F;
constexpr float32 NEAR_PLANE = 0.1F;
constexpr float32 ASPECT = 16.0F / 9.0F;
constexpr float32 ARM_LENGTH = 4;
constexpr float32 PIVOT_HEIGHT = 1.4F;
constexpr float32 SHOULDER = 0.8F;
constexpr float64 VISIBLE_TARGET = 0.75;
constexpr math::Vector3d BODY_CENTER{0, 1.265, 0};
/// Fewest ticks the center ray must misjudge for the replay to have exercised the occluder.
constexpr uint32 MINIMUM_MISJUDGED_TICKS = 30;

constexpr usize REGION_COUNT = 2;
constexpr StaticArray<camera::CameraVisibilityTarget, REGION_COUNT> BODY{{
    { .CenterWorld = {0, 1.8, 0}, .Radius = 0.13F, .Weight = 0.4F },
    { .CenterWorld = {0, 0.9, 0}, .Radius = 0.3F, .Weight = 0.6F },
}};

struct Box final
{
    math::Vector3d Center{};
    math::Vector3d HalfExtents{};
};

/// Four corridor walls and the occluder, which is last.
constexpr usize BOX_COUNT = 5;
constexpr usize OCCLUDER_INDEX = BOX_COUNT - 1;
using Boxes = StaticArray<Box, BOX_COUNT>;

struct Subject final
{
    math::Vector3d PositionWorld{};
    float64 Yaw = 0;
};

using Route = StaticArray<Subject, ROUTE_TICKS>;

Route MakeRoute() noexcept
{
    Route route{};
    math::Vector3d position{};
    for (uint32 tick = 0; tick < ROUTE_TICKS; ++tick)
    {
        const float64 turn =
            tick < CORNER_TICK ? 0.0 : math::Min(static_cast<float64>(tick - CORNER_TICK) / TURN_TICKS, 1.0);
        const float64 yaw = math::kHalfPi * turn;
        route[tick] = { .PositionWorld = position, .Yaw = yaw };
        position = position + math::Vector3d{-math::Sin(yaw), 0, -math::Cos(yaw)} * STEP_LENGTH;
    }
    return route;
}

Boxes MakeBoxes(float64 exitZ) noexcept
{
    constexpr float64 HALF_WIDTH = 1.5;
    constexpr float64 THICKNESS = 0.2;
    constexpr float64 HALF_HEIGHT = 3;
    constexpr float64 BACK_Z = 12;
    constexpr float64 FAR_X = -40;
    const auto makeSlab = [](float64 minimumX, float64 maximumX, float64 minimumZ, float64 maximumZ) {
        return Box
        {
            .Center = {0.5 * (minimumX + maximumX), 1, 0.5 * (minimumZ + maximumZ)},
            .HalfExtents = {0.5 * (maximumX - minimumX), HALF_HEIGHT, 0.5 * (maximumZ - minimumZ)},
        };
    };
    Boxes boxes{};
    boxes[0] = makeSlab(HALF_WIDTH, HALF_WIDTH + THICKNESS, exitZ - HALF_WIDTH - THICKNESS, BACK_Z);
    boxes[1] = makeSlab(-HALF_WIDTH - THICKNESS, -HALF_WIDTH, exitZ + HALF_WIDTH, BACK_Z);
    boxes[2] = makeSlab(FAR_X, HALF_WIDTH + THICKNESS, exitZ - HALF_WIDTH - THICKNESS, exitZ - HALF_WIDTH);
    boxes[OCCLUDER_INDEX - 1] = makeSlab(FAR_X, -HALF_WIDTH, exitZ + HALF_WIDTH, exitZ + HALF_WIDTH + THICKNESS);
    boxes[OCCLUDER_INDEX].HalfExtents = {0.5, 0.35, 0.1};
    return boxes;
}

/// Same schedule as the native fixture: slide in over the torso, rise to the head, slide out before the corner.
math::Vector3d GetOccluderCenter(math::Vector3d subjectWorld, uint32 tick) noexcept
{
    constexpr uint32 GONE_TICK = 85;
    if (tick >= GONE_TICK)
    {
        return {0, 50, 0};
    }
    const float64 time = static_cast<float64>(tick);
    const float64 cover = math::Clamp((time - 15) / 10, 0.0, 1.0) - math::Clamp((time - 75) / 10, 0.0, 1.0);
    const float64 rise = math::Clamp((time - 40) / 15, 0.0, 1.0);
    return subjectWorld + math::Vector3d{1.6 - 1.1 * cover, 1.02 + 1.165 * rise, 1};
}

bool HasSegmentHit(math::Vector3d start, math::Vector3d end, const Box& box) noexcept
{
    constexpr usize AXIS_COUNT = 3;
    const math::Vector3d delta = end - start;
    const math::Vector3d offset = box.Center - start;
    const StaticArray<float64, AXIS_COUNT> deltas{{delta.X, delta.Y, delta.Z}};
    const StaticArray<float64, AXIS_COUNT> offsets{{offset.X, offset.Y, offset.Z}};
    const StaticArray<float64, AXIS_COUNT> extents{{box.HalfExtents.X, box.HalfExtents.Y, box.HalfExtents.Z}};
    float64 entry = 0;
    float64 exit = 1;
    for (usize axis = 0; axis < AXIS_COUNT; ++axis)
    {
        if (deltas[axis] == 0)
        {
            if (math::Abs(offsets[axis]) > extents[axis])
            {
                return false;
            }
            continue;
        }
        const float64 first = (offsets[axis] - extents[axis]) / deltas[axis];
        const float64 second = (offsets[axis] + extents[axis]) / deltas[axis];
        entry = math::Max(entry, math::Min(first, second));
        exit = math::Min(exit, math::Max(first, second));
    }
    return entry <= exit;
}

/// Unoccluded fraction of one region's silhouette on a dense grid over its tangent circle.
float64 MeasureSilhouette(const Boxes& boxes, math::Vector3d eye, const camera::CameraVisibilityTarget& region) noexcept
{
    constexpr uint32 RESOLUTION = 32;
    const float64 radius = static_cast<float64>(region.Radius);
    const math::Vector3d toEye = eye - region.CenterWorld;
    const float64 distance = math::Length(toEye);
    const math::Vector3d normal = toEye * (1 / distance);
    const math::Vector3d circleCenter = region.CenterWorld + normal * (radius * radius / distance);
    const float64 circleRadius = radius * math::Sqrt(1 - radius * radius / (distance * distance));
    const math::Vector3d sideways = math::Cross({0, 1, 0}, normal);
    const math::Vector3d right = sideways * (circleRadius / math::Length(sideways));
    const math::Vector3d up = math::Cross(normal, right);
    uint32 visible = 0;
    uint32 total = 0;
    for (uint32 cell = 0; cell < RESOLUTION * RESOLUTION; ++cell)
    {
        const float64 x = (2.0 * (cell % RESOLUTION) + 1) / RESOLUTION - 1;
        const float64 y = (2.0 * (cell / RESOLUTION) + 1) / RESOLUTION - 1;
        if (x * x + y * y > 1)
        {
            continue;
        }
        ++total;
        const math::Vector3d point = circleCenter + right * x + up * y;
        bool isHidden = false;
        for (const Box& box : boxes)
        {
            isHidden = isHidden == true || HasSegmentHit(eye, point, box) == true;
        }
        visible += isHidden == true ? 0U : 1U;
    }
    return static_cast<float64>(visible) / total;
}

/// One posed collision world of the fixture's boxes.
struct Scene final
{
    collision::GeometryStore Store{};
    collision::CollisionWorld World{};
    StaticArray<collision::ColliderHandle, BOX_COUNT> Colliders{};

    [[nodiscard]] bool TryBuild(const Boxes& boxes) noexcept
    {
        if (Store.TryInitialize({ .MaxShapes = BOX_COUNT }) != collision::Status::Success ||
            World.TryInitialize(Store, { .MaxColliders = BOX_COUNT }) != collision::Status::Success)
        {
            return false;
        }
        for (usize index = 0; index < BOX_COUNT; ++index)
        {
            collision::ShapeHandle shape;
            if (Store.TryAddPrimitive(
                    { .Kind = collision::ConvexShapeKind::Box, .HalfExtentsMeters = boxes[index].HalfExtents },
                    shape) != collision::Status::Success ||
                World.TryCreateCollider(
                    { .Shape = shape, .Pose = { .PositionWorld = boxes[index].Center }, .Binding = index + 1 },
                    Colliders[index]) != collision::Status::Success ||
                Store.TryRelease(shape) != collision::Status::Success)
            {
                return false;
            }
        }
        return true;
    }
};

/// Ticks judged by the oracle at the published eye.
struct ReplayRecord final
{
    uint32 FalseVisibleTicks = 0;
    uint32 BelowTargetTicks = 0;
};

bool TryReplay(const Route& route, bool shouldProbeRegions, ReplayRecord& outRecord) noexcept
{
    Boxes boxes = MakeBoxes(route[ROUTE_TICKS - 1].PositionWorld.Z);
    boxes[OCCLUDER_INDEX].Center = GetOccluderCenter({}, 0);
    Scene scene;
    camera::CameraDirector director;
    const camera::CameraRigRequest chase
    {
        .Definition =
        {
            .Recipe = camera::CameraRecipe::Orbit,
            .Lens =
            {
                .Projection = camera::CameraProjection::PerspectiveInfinite,
                .VerticalFov = VERTICAL_FOV,
                .NearPlane = NEAR_PLANE,
            },
            .Orbit =
            {
                .PivotOffset = {0, PIVOT_HEIGHT, 0},
                .ShoulderOffset = {SHOULDER, 0, 0},
                .ArmLength = ARM_LENGTH,
            },
            .Collision =
            {
                .IsEnabled = true,
                .MinimumBoomLength = 1,
                .ShouldTryAlternateShoulder = true,
                .ShouldTryCenteredBoom = true,
                .Visibility = { .IsEnabled = true },
            },
        },
        .BindingId = SUBJECT,
    };
    if (scene.TryBuild(boxes) == false || director.SetBaseRig(chase) != camera::CameraStatus::Success)
    {
        return false;
    }
    ReplayRecord record;
    for (uint32 tick = 0; tick < ROUTE_TICKS; ++tick)
    {
        const math::Vector3d subject = route[tick].PositionWorld;
        Box& occluder = boxes[OCCLUDER_INDEX];
        occluder.Center = GetOccluderCenter(subject, tick);
        StaticArray<camera::CameraVisibilityTarget, REGION_COUNT> regions = BODY;
        for (camera::CameraVisibilityTarget& region : regions)
        {
            region.CenterWorld = region.CenterWorld + subject;
        }
        const camera::CameraVisibilityTarget center{ .CenterWorld = subject + BODY_CENTER };
        const camera::CameraTargetSample target{ .Position = subject, .BindingId = SUBJECT };
        collision::CollisionReadView view;
        if (scene.World.TrySetColliderPose(scene.Colliders[OCCLUDER_INDEX], { .PositionWorld = occluder.Center }) !=
                collision::Status::Success ||
            scene.World.TryAcquireReadView(view) != collision::Status::Success)
        {
            return false;
        }
        const camera::physics::CollisionWorldCameraQueries queries(view, {}, tick + 1);
        camera::CameraFrameInput frame
        {
            .PreviousTick = tick,
            .CurrentTick = tick + 1,
            .PresentationSequence = tick,
            .DeltaSeconds = TICK_SECONDS,
            .Control = { .Yaw = static_cast<float32>(route[tick].Yaw), .Pitch = CHASE_PITCH },
            .Targets = {&target, 1},
            .CollisionQueriesOrNull = &queries,
            .ViewportAspect = ASPECT,
            .VisibilityTargets = {&center, 1},
        };
        if (shouldProbeRegions == true)
        {
            frame.VisibilityTargets =
                BorrowedView<const camera::CameraVisibilityTarget>(regions.GetData(), REGION_COUNT);
        }
        camera::CameraSample sample;
        camera::CameraDirectorTrace trace;
        const camera::CameraStatus status = director.TryUpdate(frame, sample, &trace);
        view.Release();
        const camera::CameraVisibilityTrace& visibility = trace.Collision.Visibility;
        if (status != camera::CameraStatus::Success || visibility.Status != camera::CameraVisibilityStatus::Complete ||
            visibility.CastCount > camera::MAX_CAMERA_VISIBILITY_CASTS ||
            trace.Collision.QueryCount > camera::MAX_CAMERA_COLLISION_QUERIES)
        {
            return false;
        }
        float64 visibleWeight = 0;
        for (const camera::CameraVisibilityTarget& region : regions)
        {
            visibleWeight +=
                static_cast<float64>(region.Weight) * MeasureSilhouette(boxes, sample.Pose.Position, region);
        }
        const bool isBelowTarget = visibleWeight < VISIBLE_TARGET;
        record.BelowTargetTicks += isBelowTarget == true ? 1U : 0U;
        record.FalseVisibleTicks += isBelowTarget == true && visibility.IsTargetMet == true ? 1U : 0U;
    }
    outRecord = record;
    return true;
}
} // namespace

/// The center ray accepts a mostly hidden body for the whole occlusion; region probes recover it every tick.
bool ExerciseInstalledCameraVisibility() noexcept
{
    const Route route = MakeRoute();
    ReplayRecord center;
    ReplayRecord regions;
    return TryReplay(route, false, center) == true && TryReplay(route, true, regions) == true &&
           center.FalseVisibleTicks >= MINIMUM_MISJUDGED_TICKS && center.BelowTargetTicks == center.FalseVisibleTicks &&
           regions.FalseVisibleTicks == 0 && regions.BelowTargetTicks == 0;
}
