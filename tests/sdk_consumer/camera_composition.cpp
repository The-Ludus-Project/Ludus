// Installed-SDK replay of the C3 framing and comfort fixtures, through exported targets only. The renderer's own
// projection judges every position, and rays against the known occluder judge what a view shows.
// See "Choosing between framed views" and "Comfort and follow trial" in docs/architecture/camera-systems.md.

#include "camera_projection.hpp"

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/comfort_trial.hpp>
#include <ludus/gameplay/camera/director.hpp>
#include <ludus/gameplay/camera/framing_candidates.hpp>
#include <ludus/gameplay/camera/physics/collision_world_queries.hpp>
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
using ludus::foundation::usize;

constexpr uint32 HEIGHT = 720;
constexpr uint32 WIDE_WIDTH = 1280;
constexpr uint32 TALL_WIDTH = 396;
constexpr float32 PIXEL_TOLERANCE = 0.05F;
constexpr float32 SAFE_MARGIN = 0.1F;
constexpr float32 DOLLY_LIMIT = 12;
constexpr float32 VERTICAL_FOV = 0.9F;
constexpr float32 NEAR_PLANE = 0.1F;
constexpr usize PAIR = 2;
using Views = StaticArray<camera::CameraSample, PAIR>;
using Targets = StaticArray<camera::CameraFramingTarget, PAIR>;

constexpr Targets SUBJECTS{{
    { .CenterWorld = {-1.1, 0.5, 0.6}, .Radius = 0.4F },
    { .CenterWorld = {1.1, 0.5, -0.6}, .Radius = 0.4F },
}};

camera::CameraFramingParameters MakeFraming() noexcept
{
    return
    {
        .IsEnabled = true,
        .Composition = {0.5F, 0.5F},
        .SafeRectangle = { .Minimum = {SAFE_MARGIN, SAFE_MARGIN}, .Maximum = {1 - SAFE_MARGIN, 1 - SAFE_MARGIN} },
        .MaximumDolly = DOLLY_LIMIT,
    };
}

camera::CameraSample MakeView() noexcept
{
    constexpr float64 START_DISTANCE = 6;
    camera::CameraSample view;
    view.Pose.Position = {0, 0.5, START_DISTANCE};
    view.Lens =
    {
        .Projection = camera::CameraProjection::PerspectiveInfinite,
        .VerticalFov = VERTICAL_FOV,
        .NearPlane = NEAR_PLANE,
    };
    return view;
}

float32 GetAspect(uint32 width) noexcept
{
    return static_cast<float32>(width) / static_cast<float32>(HEIGHT);
}

/// Whether the renderer draws both subjects inside the safe rectangle with the first on the requested side.
bool IsShotDrawn(const camera::CameraSample& sample, uint32 width, bool isFirstLeft) noexcept
{
    const float32 widthPixels = static_cast<float32>(width);
    const float32 heightPixels = static_cast<float32>(HEIGHT);
    StaticArray<math::Vector2, PAIR> centers{};
    for (usize index = 0; index < PAIR; ++index)
    {
        const camera::CameraFramingTarget& subject = SUBJECTS[index];
        for (const math::Vector3 axis : {math::Vector3{1, 0, 0}, math::Vector3{0, 1, 0}, math::Vector3{0, 0, 1}})
        {
            for (const float32 side : {-1.0F, 1.0F})
            {
                const math::Vector3 offset = axis * (side * subject.Radius);
                math::Vector2 pixel;
                if (TryProjectPoint(sample,
                                    subject.CenterWorld + math::Vector3d{static_cast<float64>(offset.X),
                                                                         static_cast<float64>(offset.Y),
                                                                         static_cast<float64>(offset.Z)},
                                    width,
                                    HEIGHT,
                                    pixel) == false ||
                    pixel.X < widthPixels * SAFE_MARGIN - PIXEL_TOLERANCE ||
                    pixel.X > widthPixels * (1 - SAFE_MARGIN) + PIXEL_TOLERANCE ||
                    pixel.Y < heightPixels * SAFE_MARGIN - PIXEL_TOLERANCE ||
                    pixel.Y > heightPixels * (1 - SAFE_MARGIN) + PIXEL_TOLERANCE)
                {
                    return false;
                }
            }
        }
        if (TryProjectPoint(sample, subject.CenterWorld, width, HEIGHT, centers[index]) == false)
        {
            return false;
        }
    }
    return (centers[0].X < centers[1].X) == isFirstLeft;
}

/// One subject at the center and at a third: same direction and depth, only the image position moves.
bool ExerciseSinglePlacement() noexcept
{
    constexpr float32 THIRD = 1.0F / 3.0F;
    const camera::CameraFramingTarget& subject = SUBJECTS[0];
    for (const uint32 width : {WIDE_WIDTH, TALL_WIDTH})
    {
        for (const float32 composition : {0.5F, THIRD})
        {
            camera::CameraFramingParameters framing = MakeFraming();
            framing.Composition = {composition, composition};
            const camera::CameraSample nominal = MakeView();
            camera::CameraSample sample;
            camera::CameraFramingTrace trace;
            math::Vector2 pixel;
            if (camera::TryFitCameraFraming(nominal, framing, {&subject, 1}, GetAspect(width), sample, trace) !=
                    camera::CameraStatus::Success ||
                trace.Status != camera::CameraFramingStatus::Fits || sample.Lens != nominal.Lens ||
                sample.Pose.Orientation != nominal.Pose.Orientation ||
                sample.Pose.Position.Z != nominal.Pose.Position.Z ||
                TryProjectPoint(sample, subject.CenterWorld, width, HEIGHT, pixel) == false ||
                math::Distance(pixel,
                               {composition * static_cast<float32>(width),
                                composition * static_cast<float32>(HEIGHT)}) > PIXEL_TOLERANCE)
            {
                return false;
            }
        }
    }
    return true;
}

/// A limited group reports the subject and edge the renderer shows outside, and keeps the authored direction.
bool ExerciseLimitedFraming() noexcept
{
    constexpr float32 LEFT_COMPOSITION = 0.3F;
    for (const usize outside : {usize{0}, usize{1}})
    {
        camera::CameraFramingParameters framing = MakeFraming();
        framing.MaximumDolly = 0;
        framing.Composition.X = outside == 0 ? LEFT_COMPOSITION : 1 - LEFT_COMPOSITION;
        camera::CameraRigDefinition definition{ .Pose = MakeView().Pose, .Lens = MakeView().Lens, .Framing = framing };
        camera::CameraDirector director;
        camera::CameraSample sample;
        camera::CameraDirectorTrace trace;
        if (director.SetBaseRig({ .Definition = definition }) != camera::CameraStatus::Success ||
            director.TryUpdate(
                {
                    .ViewportAspect = GetAspect(TALL_WIDTH),
                    .FramingTargets = {SUBJECTS.GetData(), PAIR},
                },
                sample,
                &trace) != camera::CameraStatus::Success ||
            trace.Framing.Status != camera::CameraFramingStatus::FramingLimited ||
            trace.Framing.Limit != camera::CameraFramingLimit::AuthoredLimits || trace.Framing.TargetCount != PAIR ||
            sample.Pose.Orientation != definition.Pose.Orientation ||
            camera::ValidateCameraSample(sample) != camera::CameraStatus::Success)
        {
            return false;
        }
        const camera::CameraFramingRectangle& bounds = trace.Framing.TargetBounds[outside];
        const camera::CameraFramingRectangle& safe = trace.Framing.SafeRectangle;
        // Compare the named edge with the subject's nearest silhouette point drawn by the renderer.
        const float64 side = outside == 0 ? -1 : 1;
        const math::Vector3d edgeWorld =
            SUBJECTS[outside].CenterWorld + math::Vector3d{side * static_cast<float64>(SUBJECTS[outside].Radius), 0, 0};
        math::Vector2 pixel;
        if (TryProjectPoint(sample, edgeWorld, TALL_WIDTH, HEIGHT, pixel) == false)
        {
            return false;
        }
        const float32 image = pixel.X / static_cast<float32>(TALL_WIDTH);
        const bool isNamed = outside == 0 ? bounds.Minimum.X < safe.Minimum.X : bounds.Maximum.X > safe.Maximum.X;
        const bool isDrawnOutside = outside == 0 ? image < safe.Minimum.X : image > safe.Maximum.X;
        const bool isConservative = outside == 0 ? bounds.Minimum.X <= image : bounds.Maximum.X >= image;
        if (isNamed == false || isDrawnOutside == false || isConservative == false)
        {
            return false;
        }
    }
    return true;
}

/// The renderer keeps the highest priority on screen while a less important subject leaves it, and an eased subject
/// joins without the jump of a sudden one.
bool ExercisePrioritizedFraming() noexcept
{
    constexpr uint32 HIGHEST_PRIORITY = 2;
    constexpr float64 WIDEST_SEPARATION = 20;
    constexpr uint32 EASE_FRAMES = 30;
    camera::CameraFramingParameters framing = MakeFraming();
    framing.MaximumDolly = 1;
    Targets targets = SUBJECTS;
    targets[0].Priority = HIGHEST_PRIORITY;
    targets[1].Priority = 1;
    targets[1].CenterWorld.X = WIDEST_SEPARATION;
    camera::CameraSample sample;
    camera::CameraFramingTrace trace;
    float64 largestStep = 0;
    math::Vector3d firstEye;
    math::Vector3d previousEye;
    for (uint32 frame = 0; frame <= EASE_FRAMES; ++frame)
    {
        targets[1].Weight = static_cast<float32>(frame) / static_cast<float32>(EASE_FRAMES);
        math::Vector2 pixel;
        const float64 radius = static_cast<float64>(targets[0].Radius);
        if (camera::TryFitCameraFraming(MakeView(),
                                        framing,
                                        {targets.GetData(), PAIR},
                                        GetAspect(WIDE_WIDTH),
                                        sample,
                                        trace) != camera::CameraStatus::Success ||
            TryProjectPoint(sample, targets[0].CenterWorld - math::Vector3d{radius, 0, 0}, WIDE_WIDTH, HEIGHT, pixel) ==
                false ||
            pixel.X < static_cast<float32>(WIDE_WIDTH) * SAFE_MARGIN - PIXEL_TOLERANCE)
        {
            return false;
        }
        firstEye = frame == 0 ? sample.Pose.Position : firstEye;
        largestStep = frame == 0 ? 0 : math::Max(largestStep, math::Distance(sample.Pose.Position, previousEye));
        previousEye = sample.Pose.Position;
    }
    return trace.Status == camera::CameraFramingStatus::FramingLimited && trace.HasLostPriority == true &&
           trace.LostPriority == 1 && largestStep < math::Distance(previousEye, firstEye) / 4;
}

/// Each requested order selects the side that the renderer draws in that order.
bool ExerciseScreenOrder() noexcept
{
    Views views{{MakeView(), {}}};
    const BorrowedView<const camera::CameraFramingTarget> targets{SUBJECTS.GetData(), PAIR};
    if (camera::TryTurnFramingView(views[0], targets, math::kPiF, views[1]) != camera::CameraStatus::Success)
    {
        return false;
    }
    for (const uint32 width : {WIDE_WIDTH, TALL_WIDTH})
    {
        for (const bool isFirstLeft : {true, false})
        {
            camera::CameraFramingSelection selection;
            if (camera::TrySelectCameraFraming(
                    {
                        .NominalViews = {views.GetData(), PAIR},
                        .Framing = MakeFraming(),
                        .Targets = targets,
                        .ViewportAspect = GetAspect(width),
                        .Order = isFirstLeft == true ? camera::CameraScreenOrder::FirstLeftOfSecond
                                                     : camera::CameraScreenOrder::FirstRightOfSecond,
                    },
                    selection) != camera::CameraStatus::Success ||
                selection.Index != (isFirstLeft == true ? 0U : 1U) ||
                selection.Candidates[selection.Index].Outcome != camera::CameraFramingOutcome::Accepted ||
                IsShotDrawn(selection.Candidates[selection.Index].Sample, width, isFirstLeft) == false)
            {
                return false;
            }
        }
    }
    return true;
}

constexpr math::Vector3d WALL_CENTER{0.75, 0.5, 2.5};
constexpr math::Vector3d WALL_HALF_EXTENTS{0.45, 0.6, 0.05};

/// Fraction of a subject's facing disc that a dense grid of rays reaches past the wall.
float64 MeasureCoverage(math::Vector3d eye, const camera::CameraFramingTarget& subject) noexcept
{
    constexpr uint32 RESOLUTION = 48;
    const math::Vector3d toSubject = subject.CenterWorld - eye;
    const math::Vector3d forward = toSubject * (1 / math::Length(toSubject));
    const math::Vector3d sideways = math::Cross(forward, {0, 1, 0});
    const math::Vector3d right = sideways * (static_cast<float64>(subject.Radius) / math::Length(sideways));
    const math::Vector3d up = math::Cross(right, forward);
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
        // The wall is thin, so its middle plane decides; the fixture keeps every edge away from the rays.
        const math::Vector3d ray = toSubject + right * x + up * y;
        const math::Vector3d crossing = eye + ray * ((WALL_CENTER.Z - eye.Z) / ray.Z);
        const bool isHidden = math::Abs(crossing.X - WALL_CENTER.X) <= WALL_HALF_EXTENTS.X &&
                              math::Abs(crossing.Y - WALL_CENTER.Y) <= WALL_HALF_EXTENTS.Y;
        visible += isHidden == true ? 0U : 1U;
    }
    return static_cast<float64>(visible) / total;
}

/// Fit and visibility are separate: a wall hides the second subject from a view whose bounds fit.
bool ExerciseOcclusion() noexcept
{
    constexpr float32 LATERAL_TURN = -0.6F;
    constexpr float32 MINIMUM_VISIBLE = 0.9F;
    collision::GeometryStore store;
    collision::CollisionWorld world;
    collision::ShapeHandle shape;
    collision::ColliderHandle collider;
    collision::CollisionReadView readView;
    if (store.TryInitialize({ .MaxShapes = 1 }) != collision::Status::Success ||
        world.TryInitialize(store, { .MaxColliders = 1 }) != collision::Status::Success ||
        store.TryAddPrimitive({ .Kind = collision::ConvexShapeKind::Box, .HalfExtentsMeters = WALL_HALF_EXTENTS },
                              shape) != collision::Status::Success ||
        world.TryCreateCollider({ .Shape = shape, .Pose = { .PositionWorld = WALL_CENTER }, .Binding = 1 }, collider) !=
            collision::Status::Success ||
        store.TryRelease(shape) != collision::Status::Success ||
        world.TryAcquireReadView(readView) != collision::Status::Success)
    {
        return false;
    }
    const camera::physics::CollisionWorldCameraQueries queries(readView, {}, 1);
    const BorrowedView<const camera::CameraFramingTarget> targets{SUBJECTS.GetData(), PAIR};
    Views views{{MakeView(), {}}};
    StaticArray<camera::CameraVisibilityTarget, PAIR> regions{};
    for (usize index = 0; index < PAIR; ++index)
    {
        regions[index] = { .CenterWorld = SUBJECTS[index].CenterWorld, .Radius = SUBJECTS[index].Radius };
    }
    camera::CameraFramingSelectionInput input
    {
        .NominalViews = {views.GetData(), 1},
        .Framing = MakeFraming(),
        .Targets = targets,
        .ViewportAspect = GetAspect(WIDE_WIDTH),
        .Order = camera::CameraScreenOrder::FirstLeftOfSecond,
        .VisibilityTargets = {regions.GetData(), PAIR},
        .QueriesOrNull = &queries,
        .MinimumVisibleWeight = MINIMUM_VISIBLE,
        .Incumbent = 0,
    };
    // Without another view the hidden shot stays drawable and says why it is not accepted.
    camera::CameraFramingSelection selection;
    bool isExpected =
        camera::TryTurnFramingView(views[0], targets, LATERAL_TURN, views[1]) == camera::CameraStatus::Success &&
        camera::TrySelectCameraFraming(input, selection) == camera::CameraStatus::Success && selection.Index == 0 &&
        selection.Candidates[0].Outcome == camera::CameraFramingOutcome::Occluded &&
        selection.Candidates[0].Framing.Status == camera::CameraFramingStatus::Fits &&
        selection.Candidates[0].Visibility.VisibleWeight == 0.5 &&
        IsShotDrawn(selection.Candidates[0].Sample, WIDE_WIDTH, true) == true &&
        MeasureCoverage(selection.Candidates[0].Sample.Pose.Position, SUBJECTS[0]) == 1 &&
        MeasureCoverage(selection.Candidates[0].Sample.Pose.Position, SUBJECTS[1]) == 0;
    input.NominalViews = {views.GetData(), PAIR};
    isExpected = isExpected == true &&
                 camera::TrySelectCameraFraming(input, selection) == camera::CameraStatus::Success &&
                 selection.Index == 1 && selection.HasSwitched == true &&
                 selection.Candidates[1].Outcome == camera::CameraFramingOutcome::Accepted &&
                 IsShotDrawn(selection.Candidates[1].Sample, WIDE_WIDTH, true) == true &&
                 MeasureCoverage(selection.Candidates[1].Sample.Pose.Position, SUBJECTS[0]) == 1 &&
                 MeasureCoverage(selection.Candidates[1].Sample.Pose.Position, SUBJECTS[1]) == 1;
    readView.Release();
    return isExpected;
}

bool TryRunRoute(const camera::CameraTrialSettings& settings, camera::CameraTrialReport& outReport) noexcept
{
    constexpr float64 FRAME_SECONDS = 1.0 / 90.0;
    camera::CameraComfortTrial trial;
    if (trial.TryStart(settings) != camera::CameraStatus::Success)
    {
        return false;
    }
    math::Vector2 startPixel;
    bool hasStart = false;
    float32 largestShift = 0;
    while (trial.IsRunning() == true)
    {
        camera::CameraSample sample;
        camera::CameraDirectorTrace trace;
        math::Vector2 pixel;
        if (trial.TryAdvance(FRAME_SECONDS, GetAspect(WIDE_WIDTH), nullptr, sample, &trace) !=
                camera::CameraStatus::Success ||
            TryProjectPoint(trace.Stable, trial.GetReport().TargetWorld, WIDE_WIDTH, HEIGHT, pixel) == false)
        {
            return false;
        }
        if (hasStart == false)
        {
            startPixel = pixel;
            hasStart = true;
        }
        if (trial.GetReport().Tick > camera::CAMERA_TRIAL_TURN_TICK)
        {
            largestShift = math::Max(largestShift, math::Distance(pixel, startPixel));
        }
    }
    outReport = trial.GetReport();
    // The reported peak is the one the renderer draws.
    return math::Abs(largestShift - static_cast<float32>(outReport.PeakDisplacement) * static_cast<float32>(HEIGHT)) <
           PIXEL_TOLERANCE * 2;
}

bool HasSameOutcome(const camera::CameraTrialReport& left, const camera::CameraTrialReport& right) noexcept
{
    return left.Tick == right.Tick && left.LookTicks == right.LookTicks && left.View.Yaw == right.View.Yaw &&
           left.View.Pitch == right.View.Pitch && left.HasAction == true && right.HasAction == true &&
           left.ActionView.Yaw == right.ActionView.Yaw && left.ActionOriginWorld == right.ActionOriginWorld &&
           left.CutCount == 0 && right.CutCount == 0;
}

/// The comfort route: neither roll strength, the impulse nor follow lag changes aim or action.
bool ExerciseComfortRoute() noexcept
{
    constexpr float32 ARM_LENGTH = 5;
    constexpr float32 IMPULSE_ROLL = 0.12F;
    constexpr float32 REDUCED_ROLL = 0.25F;
    constexpr float32 FOLLOW_LAG_SECONDS = 0.25F;
    camera::CameraTrialSettings settings;
    settings.Rig.Recipe = camera::CameraRecipe::Orbit;
    settings.Rig.Lens = MakeView().Lens;
    settings.Rig.Orbit.ArmLength = ARM_LENGTH;
    settings.Impulse = { .DurationSeconds = 0.5F, .RotationLocal = {0, 0, IMPULSE_ROLL} };
    camera::CameraTrialReport authored;
    camera::CameraTrialReport reduced;
    camera::CameraTrialReport control;
    camera::CameraTrialReport lagged;
    if (TryRunRoute(settings, authored) == false)
    {
        return false;
    }
    settings.Comfort.Roll = REDUCED_ROLL;
    if (TryRunRoute(settings, reduced) == false)
    {
        return false;
    }
    settings.HasImpulse = false;
    if (TryRunRoute(settings, control) == false)
    {
        return false;
    }
    settings.Rig.Damping.PivotSmoothTimeSeconds = FOLLOW_LAG_SECONDS;
    if (TryRunRoute(settings, lagged) == false)
    {
        return false;
    }
    return HasSameOutcome(authored, reduced) == true && HasSameOutcome(authored, control) == true &&
           HasSameOutcome(authored, lagged) == true && authored.PeakDisplacement == reduced.PeakDisplacement &&
           authored.PeakDisplacement == control.PeakDisplacement && authored.SettleSeconds == 0 &&
           lagged.PeakDisplacement > static_cast<float64>(settings.FramingBand) && lagged.SettleSeconds > 0 &&
           lagged.IsInsideBand == true;
}
} // namespace

bool ExerciseInstalledCameraComposition() noexcept
{
    return ExerciseSinglePlacement() == true && ExerciseLimitedFraming() == true &&
           ExercisePrioritizedFraming() == true && ExerciseScreenOrder() == true && ExerciseOcclusion() == true &&
           ExerciseComfortRoute() == true;
}
