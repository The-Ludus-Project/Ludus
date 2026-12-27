#include <ludus/content/camera_source/physical_camera_source.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/precision.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/collision.hpp>
#include <ludus/gameplay/camera/director.hpp>
#include <ludus/gameplay/camera/evaluation.hpp>
#include <ludus/gameplay/camera/physical_camera.hpp>
#include <ludus/gameplay/camera/physics/collision_world_queries.hpp>
#include <ludus/graphics/renderer/views.hpp>
#include <ludus/physics/collision/collision_world.h>
#include <ludus/physics/collision/geometry_store.h>

#include <string_view>

bool ExerciseInstalledCamera() noexcept
{
    using namespace ludus::gameplay::camera;
    const CameraRigDefinition definition{ .Recipe = CameraRecipe::OrthographicFollow, .FollowOffset = {2, 3} };
    const CameraTargetSample target{ .Position = {1.0e12 + 0.25, 4, 0} };
    CameraSample sample;
    CameraTrace trace;
    return TryEvaluateCamera(definition, { .OutputId = 7 }, &target, sample, &trace) == CameraStatus::Success &&
           sample.Pose.Position.X == 1.0e12 + 2.25 && sample.Pose.Position.Y == 7 && sample.OutputId == 7 &&
           trace.Published.OutputId == 7 && ValidateCameraSample(sample) == CameraStatus::Success;
}

namespace
{
namespace camera = ludus::gameplay::camera;
namespace math = ludus::foundation::math;
namespace renderer = ludus::graphics::renderer;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::uint64;

constexpr uint32 DRAWABLE_WIDTH = 1280;
constexpr uint32 DRAWABLE_HEIGHT = 720;
constexpr uint64 PLAYER_BINDING = 7;
/// The recognizable World target: the player's chest, the orbit pivot both perspective rigs share.
constexpr math::Vector3d TARGET_FEET{4, 0, -3};
constexpr math::Vector3 TARGET_CHEST_OFFSET{0, 1.5F, 0};
constexpr math::Vector3d TARGET_CHEST{4, 1.5, -3};

/// Projection through the installed renderer interface: rigid inverse pose, renderer-owned lens factory.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): drawable width then height.
bool TryProjectPoint(const camera::CameraSample& sample,
                     math::Vector3d pointWorld,
                     uint32 width,
                     uint32 height,
                     math::Vector2& outPixel) noexcept
{
    math::TransformTRS pose{ .Rotation = sample.Pose.Orientation };
    math::Affine3 viewToWorld;
    math::Affine3 worldToView;
    if (math::TryMakeRelative(sample.Pose.Position, {}, 1.0e4, pose.Translation) != math::MathStatus::Success ||
        math::TryToAffine3(pose, 1e-4F, viewToWorld) != math::MathStatus::Success ||
        math::TryInverse(viewToWorld, worldToView) != math::MathStatus::Success)
    {
        return false;
    }
    const float32 aspect = static_cast<float32>(width) / static_cast<float32>(height);
    renderer::ProjectionDescription projection
    {
        .WorldToView = math::ToMatrix4(worldToView),
        .VerticalFovRadians = sample.Lens.VerticalFov,
        .OrthographicHeight = math::Max(sample.Lens.VerticalSpan, sample.Lens.MinimumVisibleWidth / aspect),
        .Near = sample.Lens.NearPlane,
        .Far = sample.Lens.FarPlane,
    };
    projection.Kind = sample.Lens.Projection == camera::CameraProjection::OrthographicFinite
                          ? renderer::ProjectionKind::Orthographic
                      : sample.Lens.Projection == camera::CameraProjection::PerspectiveFinite
                          ? renderer::ProjectionKind::Perspective
                          : renderer::ProjectionKind::PerspectiveInfinite;
    renderer::ViewMapping mapping;
    renderer::ViewDescription view;
    if (renderer::ResolveViewMapping(
            {
                .Width = static_cast<float32>(width),
                .Height = static_cast<float32>(height),
            },
            { .Width = width, .Height = height },
            width,
            height,
            mapping) != ludus::graphics::rhi::RasterStatus::Ready ||
        renderer::BuildViewDescription(projection, mapping, view) != ludus::graphics::rhi::RasterStatus::Ready)
    {
        return false;
    }
    const math::Vector4 clip = view.WorldToClip * math::Vector4{static_cast<float32>(pointWorld.X),
                                                                static_cast<float32>(pointWorld.Y),
                                                                static_cast<float32>(pointWorld.Z),
                                                                1};
    math::Vector3 ndc;
    if (clip.W <= 0 || math::TryPerspectiveDivide(clip, 1e-6F, ndc) != math::MathStatus::Success)
    {
        return false;
    }
    outPixel = {(ndc.X + 1) * 0.5F * static_cast<float32>(width), (1 - ndc.Y) * 0.5F * static_cast<float32>(height)};
    return true;
}

camera::CameraRigRequest MakeOrbit(float32 arm, float32 fov, float32 shoulder) noexcept
{
    return
    {
        .Definition =
        {
            .Recipe = camera::CameraRecipe::Orbit,
            .Lens =
            {
                .Projection = camera::CameraProjection::PerspectiveInfinite,
                .VerticalFov = fov,
                .NearPlane = 0.1F,
            },
            .Orbit = { .PivotOffset = TARGET_CHEST_OFFSET, .ShoulderOffset = {shoulder, 0, 0}, .ArmLength = arm },
        },
        .BindingId = PLAYER_BINDING,
        .Transition = { .DurationSeconds = 1, .Path = camera::CameraBlendPath::AroundPivot },
    };
}

/// Orthographic overview straight above the target.
camera::CameraRigRequest MakeOverview() noexcept
{
    camera::CameraRigRequest request
    {
        .Definition =
        {
            .Pose = { .Position = {TARGET_FEET.X, 30, TARGET_FEET.Z} },
            .Lens = { .VerticalSpan = 40, .NearPlane = 0, .FarPlane = 100 },
        },
        .Transition = { .DurationSeconds = 1 },
    };
    return math::TryFromAxisAngle({1, 0, 0}, -math::kHalfPiF, request.Definition.Pose.Orientation) ==
                   math::MathStatus::Success
               ? request
               : camera::CameraRigRequest{};
}

/// One recorded presentation: the target's screen position and the cut flags the renderer would read.
struct FrameRecord final
{
    math::Vector2 TargetPixel{};
    camera::CameraCutReason CutReason = camera::CameraCutReason::None;
    uint64 DiscontinuityRevision = 0;
    bool IsBlending = false;
};

struct Presentation final
{
    camera::CameraDirector Director{};
    camera::CameraTargetSample Target{ .Position = TARGET_FEET, .BindingId = PLAYER_BINDING };
    uint64 Sequence = 0;
    camera::CameraSample Sample{};
    camera::CameraDirectorTrace Trace{};
    FrameRecord Record{};

    bool Step(float64 dt) noexcept
    {
        ++Sequence;
        const camera::CameraFrameInput input
        {
            .PreviousTick = Sequence,
            .CurrentTick = Sequence,
            .PresentationSequence = Sequence,
            .DeltaSeconds = dt,
            .Control = { .Yaw = 0.6F, .Pitch = -0.25F },
            .Targets = {&Target, 1},
        };
        if (Director.TryUpdate(input, Sample, &Trace) != camera::CameraStatus::Success)
        {
            return false;
        }
        Record =
        {
            .CutReason = Trace.CutReason,
            .DiscontinuityRevision = Sample.DiscontinuityRevision,
            .IsBlending = Trace.IsBlending,
        };
        return TryProjectPoint(Sample, TARGET_CHEST, DRAWABLE_WIDTH, DRAWABLE_HEIGHT, Record.TargetPixel);
    }
};

/// Reverse a shared-pivot mode change mid-blend at one render rate and check target continuity.
bool ExerciseModeReversal(uint32 rate) noexcept
{
    const float64 dt = 1.0 / rate;
    Presentation presentation;
    const camera::CameraRigRequest explore = MakeOrbit(6, 1.0F, 0);
    const camera::CameraRigRequest inspect = MakeOrbit(2.5F, 0.7F, 0.6F);
    if (presentation.Director.SetBaseRig(explore) != camera::CameraStatus::Success || presentation.Step(0) == false ||
        presentation.Record.CutReason != camera::CameraCutReason::FirstPublication ||
        math::Distance(presentation.Record.TargetPixel, {DRAWABLE_WIDTH * 0.5F, DRAWABLE_HEIGHT * 0.5F}) > 0.01F ||
        presentation.Director.SetBaseRig(inspect) != camera::CameraStatus::Success)
    {
        return false;
    }
    const uint64 revision = presentation.Record.DiscontinuityRevision;
    float32 largestBlendStep = 0;
    math::Vector2 previous = presentation.Record.TargetPixel;
    for (uint32 frame = 0; frame < rate / 2; ++frame)
    {
        if (presentation.Step(dt) == false || presentation.Record.IsBlending == false ||
            presentation.Record.DiscontinuityRevision != revision)
        {
            return false;
        }
        largestBlendStep = math::Max(largestBlendStep, math::Distance(presentation.Record.TargetPixel, previous));
        previous = presentation.Record.TargetPixel;
    }
    const camera::CameraSample shown = presentation.Sample;
    if (presentation.Director.SetBaseRig(explore) != camera::CameraStatus::Success || presentation.Step(dt) == false)
    {
        return false;
    }
    // The reversed blend starts from the last published pre-effects pose and lens (declared tolerance: one
    // centimetre and one milliradian of field of view after one frame), without a cut or a screen-space jump.
    const float32 reversalStep = math::Distance(presentation.Record.TargetPixel, previous);
    if (presentation.Trace.IsOutgoingFrozen == false || presentation.Trace.Outgoing.Pose != shown.Pose ||
        presentation.Trace.Outgoing.Lens != shown.Lens ||
        math::Length(presentation.Sample.Pose.Position - shown.Pose.Position) > 0.01 ||
        math::Abs(presentation.Sample.Lens.VerticalFov - shown.Lens.VerticalFov) > 0.001F ||
        presentation.Record.CutReason != camera::CameraCutReason::None ||
        presentation.Record.DiscontinuityRevision != revision || reversalStep > largestBlendStep + 0.5F)
    {
        return false;
    }
    for (uint32 frame = 0; frame <= rate; ++frame)
    {
        if (presentation.Step(dt) == false)
        {
            return false;
        }
    }
    return presentation.Record.IsBlending == false && presentation.Record.DiscontinuityRevision == revision &&
           math::Distance(presentation.Record.TargetPixel, {DRAWABLE_WIDTH * 0.5F, DRAWABLE_HEIGHT * 0.5F}) < 0.01F;
}

/// Overview to inspect crosses projection kinds: the contract cuts and resets view history both ways.
bool ExerciseProjectionCut(uint32 rate) noexcept
{
    const float64 dt = 1.0 / rate;
    Presentation presentation;
    if (presentation.Director.SetBaseRig(MakeOverview()) != camera::CameraStatus::Success ||
        presentation.Step(dt) == false ||
        math::Distance(presentation.Record.TargetPixel, {DRAWABLE_WIDTH * 0.5F, DRAWABLE_HEIGHT * 0.5F}) > 0.5F)
    {
        return false;
    }
    const uint64 overview = presentation.Record.DiscontinuityRevision;
    if (presentation.Director.SetBaseRig(MakeOrbit(2.5F, 0.7F, 0.6F)) != camera::CameraStatus::Success ||
        presentation.Step(dt) == false || presentation.Record.CutReason != camera::CameraCutReason::IncompatibleLens ||
        presentation.Record.IsBlending == true || presentation.Record.DiscontinuityRevision != overview + 1 ||
        presentation.Sample.Lens.Projection != camera::CameraProjection::PerspectiveInfinite)
    {
        return false;
    }
    for (uint32 frame = 0; frame < rate / 4; ++frame)
    {
        if (presentation.Step(dt) == false || presentation.Record.CutReason != camera::CameraCutReason::None)
        {
            return false;
        }
    }
    return presentation.Director.SetBaseRig(MakeOverview()) == camera::CameraStatus::Success &&
           presentation.Step(dt) == true &&
           presentation.Record.CutReason == camera::CameraCutReason::IncompatibleLens &&
           presentation.Record.DiscontinuityRevision == overview + 2;
}
bool ExerciseComposition() noexcept
{
    constexpr ludus::foundation::usize TARGET_COUNT = 2;
    constexpr uint32 TALL_WIDTH = 396;
    constexpr float32 PIXEL_TOLERANCE = 0.01F;
    constexpr float32 COMPOSITION_X = 0.38F;
    constexpr float32 COMPOSITION_Y = 0.56F;
    constexpr float32 SAFE_MARGIN = 0.1F;
    constexpr float32 DOLLY_LIMIT = 12;
    constexpr float32 NOMINAL_FOV = 0.8F;
    constexpr float32 MAXIMUM_FOV = 1.15F;
    constexpr float32 NEAR_PLANE = 0.1F;
    constexpr float32 IMPULSE_ROLL = 0.15F;
    const ludus::foundation::StaticArray<camera::CameraFramingTarget, TARGET_COUNT> targets{
        {
            { .CenterWorld = {-1.1, 0.15, -3.0}, .Radius = 0.5F },
            { .CenterWorld = {1.3, -0.25, -5.0}, .Radius = 0.7F },
        },
    };
    const camera::CameraRigDefinition definition
    {
        .Lens =
        {
            .Projection = camera::CameraProjection::PerspectiveInfinite,
            .VerticalFov = NOMINAL_FOV,
            .NearPlane = NEAR_PLANE,
        },
        .Framing =
        {
            .IsEnabled = true,
            .Composition = {COMPOSITION_X, COMPOSITION_Y},
            .SafeRectangle =
            {
                .Minimum = {SAFE_MARGIN, SAFE_MARGIN},
                .Maximum = {1 - SAFE_MARGIN, 1 - SAFE_MARGIN},
            },
            .MaximumDolly = DOLLY_LIMIT,
            .MaximumVerticalExtent = MAXIMUM_FOV,
        },
    };
    camera::CameraDirector director;
    if (director.SetBaseRig({ .Definition = definition }) != camera::CameraStatus::Success ||
        director.AddImpulse({ .EventId = 1, .DurationSeconds = 1, .RotationLocal = {0, 0, IMPULSE_ROLL} }) !=
            camera::CameraStatus::Success)
    {
        return false;
    }

    camera::CameraSample sample;
    camera::CameraDirectorTrace trace;
    camera::CameraFrameInput input{ .FramingTargets = {targets.GetData(), targets.GetSize()} };
    for (const uint32 width : {DRAWABLE_WIDTH, TALL_WIDTH})
    {
        const float32 widthPixels = static_cast<float32>(width);
        const float32 heightPixels = static_cast<float32>(DRAWABLE_HEIGHT);
        input.ViewportAspect = widthPixels / heightPixels;
        if (director.TryUpdate(input, sample, &trace) != camera::CameraStatus::Success ||
            trace.Framing.Status != camera::CameraFramingStatus::Fits || trace.Framing.HasProjection == false)
        {
            return false;
        }
        for (const camera::CameraFramingTarget& target : targets)
        {
            const float64 radius = static_cast<float64>(target.Radius);
            for (const float64 offsetZ : {-radius, radius})
            {
                for (const float64 offsetY : {-radius, radius})
                {
                    for (const float64 offsetX : {-radius, radius})
                    {
                        math::Vector2 pixel;
                        if (TryProjectPoint(trace.Stable,
                                            target.CenterWorld + math::Vector3d{offsetX, offsetY, offsetZ},
                                            width,
                                            DRAWABLE_HEIGHT,
                                            pixel) == false ||
                            pixel.X < widthPixels * SAFE_MARGIN - PIXEL_TOLERANCE ||
                            pixel.Y < heightPixels * SAFE_MARGIN - PIXEL_TOLERANCE ||
                            pixel.X > widthPixels * (1 - SAFE_MARGIN) + PIXEL_TOLERANCE ||
                            pixel.Y > heightPixels * (1 - SAFE_MARGIN) + PIXEL_TOLERANCE)
                        {
                            return false;
                        }
                    }
                }
            }
        }
        const math::Vector3d centerWorld = (targets[0].CenterWorld + targets[1].CenterWorld) * 0.5;
        math::Vector2 expectedPixel;
        expectedPixel.X = widthPixels * COMPOSITION_X;
        expectedPixel.Y = heightPixels * COMPOSITION_Y;
        math::Vector2 pointPixel;
        if (TryProjectPoint(trace.Stable, centerWorld, width, DRAWABLE_HEIGHT, pointPixel) == false ||
            math::Distance(pointPixel, expectedPixel) > PIXEL_TOLERANCE)
        {
            return false;
        }
    }
    constexpr float64 SAMPLE_AGE_SECONDS = 0.1;
    input.DeltaSeconds = SAMPLE_AGE_SECONDS;
    if (director.TryUpdate(input, sample, &trace) != camera::CameraStatus::Success ||
        sample.Pose.Orientation == trace.Stable.Pose.Orientation ||
        director.TrySetComfort({ .Roll = 0 }) != camera::CameraStatus::Success)
    {
        return false;
    }
    const camera::CameraSample stable = trace.Stable;
    input.DeltaSeconds = 0;
    return director.TryUpdate(input, sample, &trace) == camera::CameraStatus::Success && sample == stable &&
           trace.Stable == stable;
}
} // namespace

bool ExerciseInstalledCameraDirector() noexcept
{
    if (ExerciseComposition() == false)
    {
        return false;
    }
    constexpr uint32 rates[] = {30, 60, 120, 240};
    for (const uint32 rate : rates)
    {
        if (ExerciseModeReversal(rate) == false || ExerciseProjectionCut(rate) == false)
        {
            return false;
        }
    }
    return true;
}

/// C2 through installed targets: an orbit rig behind a PhysicsCollision wall shortens its boom by the near-plane
/// guard, and an enclosed anchor reports NoValidPose without changing the publication.
bool ExerciseInstalledCameraCollision() noexcept
{
    namespace collision = ludus::physics::collision;
    using namespace ludus::gameplay::camera;
    collision::GeometryStore store;
    collision::CollisionWorld world;
    collision::ShapeHandle wallShape;
    collision::ColliderHandle wall;
    // A slab whose near face is at z = 3, behind a subject at the origin.
    if (store.TryInitialize({ .MaxShapes = 1 }) != collision::Status::Success ||
        world.TryInitialize(store, { .MaxColliders = 1 }) != collision::Status::Success ||
        store.TryAddPrimitive({ .Kind = collision::ConvexShapeKind::Box, .HalfExtentsMeters = {5, 5, 2} }, wallShape) !=
            collision::Status::Success ||
        world.TryCreateCollider({ .Shape = wallShape, .Pose = { .PositionWorld = {0, 0, 5} }, .Binding = 42 }, wall) !=
            collision::Status::Success)
    {
        return false;
    }
    CameraDirector director;
    const CameraRigRequest chase
    {
        .Definition =
        {
            .Recipe = CameraRecipe::Orbit,
            .Lens = { .Projection = CameraProjection::PerspectiveInfinite, .VerticalFov = 1, .NearPlane = 0.1F },
            .Orbit = { .PivotOffset = {0, 1.5F, 0}, .ArmLength = 6 },
            .Collision = { .IsEnabled = true },
        },
        .BindingId = PLAYER_BINDING,
    };
    const CameraTargetSample targets[] = {{ .Position = {0, 0, 0}, .BindingId = PLAYER_BINDING }};
    CameraSample sample;
    CameraDirectorTrace trace;
    collision::CollisionReadView view;
    if (director.SetBaseRig(chase) != CameraStatus::Success ||
        world.TryAcquireReadView(view) != collision::Status::Success)
    {
        return false;
    }
    const physics::CollisionWorldCameraQueries queries(view, {}, 1);
    CameraFrameInput frame
    {
        .CurrentTick = 1,
        .DeltaSeconds = 1.0 / 60.0,
        .Targets = targets,
        .CollisionQueriesOrNull = &queries,
        .ViewportAspect = static_cast<float32>(DRAWABLE_WIDTH) / static_cast<float32>(DRAWABLE_HEIGHT),
    };
    if (director.TryUpdate(frame, sample, &trace) != CameraStatus::Success || trace.IsCollisionSolved == false ||
        trace.Collision.IsBoomCompressed == false || trace.Collision.BlockerId != 42 ||
        sample.Pose.Position.Z + trace.Collision.GuardRadius > 3.0)
    {
        return false;
    }
    view.Release();
    // Move the slab over the subject: the anchor and the held eye are both inside, so nothing is published.
    if (world.TrySetColliderPose(wall, { .PositionWorld = {0, 1.5, 1.5} }) != collision::Status::Success ||
        world.TryAcquireReadView(view) != collision::Status::Success)
    {
        return false;
    }
    // One adapter per update: bind the reacquired view and the moved scene's revision.
    const physics::CollisionWorldCameraQueries movedQueries(view, {}, 2);
    frame.CollisionQueriesOrNull = &movedQueries;
    const CameraSample accepted = sample;
    frame.CurrentTick = 2;
    const bool isRejected = director.TryUpdate(frame, sample, &trace) == CameraStatus::NoValidPose;
    view.Release();
    return isRejected == true && sample == accepted && director.GetPublished() == accepted &&
           store.TryRelease(wallShape) == collision::Status::Success;
}

// A 50 mm lens at f/2 on the default 36 x 24 mm sensor resolves to a 25 mm aperture and survives its JSON form.
bool ExerciseInstalledPhysicalCamera() noexcept
{
    using namespace ludus::gameplay::camera;
    namespace source = ludus::content::camera_source;
    constexpr float32 APERTURE_WORLD = 0.025F;
    constexpr float32 APERTURE_TOLERANCE = 1.0e-6F;
    PhysicalCameraSettings settings;
    settings.Lens.Authority = CameraFieldOfViewAuthority::FocalLength;
    settings.Lens.VerticalFov = 0;
    settings.Lens.FocalLengthMillimetres = 50;
    settings.Lens.FNumber = 2;
    settings.Effects.DepthOfField = CameraEffectPolicy::Physical;
    PhysicalCameraResolution resolution;
    PhysicalCameraDiagnostic diagnostic;
    if (TryResolvePhysicalCamera(settings,
                                 { .Projection = CameraProjection::PerspectiveInfinite },
                                 {},
                                 resolution,
                                 diagnostic) != CameraStatus::Success ||
        math::Abs(resolution.Optics.ApertureDiameter - APERTURE_WORLD) > APERTURE_TOLERANCE)
    {
        return false;
    }
    ludus::foundation::StaticArray<ludus::foundation::uint8, source::MAX_PHYSICAL_CAMERA_JSON_BYTES> storage{};
    std::string_view text;
    PhysicalCameraSettings parsed;
    source::PhysicalCameraSourceError error;
    if (source::WritePhysicalCamera(settings, {storage.GetData(), storage.GetSize()}, text) !=
            source::PhysicalCameraSourceStatus::Success ||
        source::ParsePhysicalCamera(text, {}, parsed, error) != source::PhysicalCameraSourceStatus::Success ||
        parsed != settings)
    {
        return false;
    }
    settings.Lens.FNumber = 0;
    return ValidatePhysicalCameraSettings(settings, diagnostic) == CameraStatus::InvalidInput &&
           diagnostic.Setting == PhysicalCameraSetting::FNumber;
}
