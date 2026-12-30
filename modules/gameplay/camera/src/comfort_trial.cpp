// Repeatable route for paired comparisons of comfort and follow settings.
//
// Thanks to Evan Todd, "The Poor Man's 3D Camera", UX section, https://etodd.io/2017/11/28/poor-mans-3d-camera/#ux.
// Adopted: a sudden change of travel leaves the player's look alone, and only the followed position may lag.
//
// Thanks to Tim Weissker, "This Lecture Makes Me Sick", IEEE TVCG 32(5), pp. 3055-3061,
// https://www.tim-weissker.de/preprints/2026-ssq-lecture.pdf. Adopted: a control run on the same route, so an
// observation can be compared with a baseline instead of an absolute threshold.

#include <ludus/gameplay/camera/comfort_trial.hpp>

#include "internal/composition.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::gameplay::camera
{
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::uint32;
using foundation::uint64;

namespace
{
constexpr float64 TICK_SECONDS = 1.0 / static_cast<float64>(CAMERA_TRIAL_TICKS_PER_SECOND);
constexpr uint64 TARGET_BINDING = 1;
constexpr uint64 IMPULSE_EVENT = 1;
/// Pointer units that turn a quarter turn left over the manual look, at the default sensitivity.
constexpr float32 LOOK_POINTER_PER_TICK =
    -math::kHalfPiF /
    (DEFAULT_POINTER_RADIANS_PER_UNIT * static_cast<float32>(CAMERA_TRIAL_LOOK_END_TICK - CAMERA_TRIAL_LOOK_TICK));

[[nodiscard]] CameraTrialEvent GetEvent(uint64 tick) noexcept
{
    if (tick >= CAMERA_TRIAL_END_TICK)
    {
        return CameraTrialEvent::Finished;
    }
    if (tick >= CAMERA_TRIAL_IMPULSE_TICK)
    {
        return CameraTrialEvent::Impulse;
    }
    if (tick >= CAMERA_TRIAL_LOOK_END_TICK)
    {
        return CameraTrialEvent::Follow;
    }
    if (tick >= CAMERA_TRIAL_LOOK_TICK)
    {
        return CameraTrialEvent::ManualLook;
    }
    return tick >= CAMERA_TRIAL_TURN_TICK ? CameraTrialEvent::TravelChange : CameraTrialEvent::Travel;
}
} // namespace

CameraStatus CameraComfortTrial::TryStart(const CameraTrialSettings& settings) noexcept
{
    if (math::IsFinite(settings.StartWorld) == false ||
        ValidateControlView(settings.StartView) != CameraStatus::Success ||
        math::IsFinite(settings.SpeedPerSecond) == false || settings.SpeedPerSecond <= 0 ||
        math::IsFinite(settings.FramingBand) == false || settings.FramingBand <= 0 ||
        settings.Rig.Recipe != CameraRecipe::Orbit || settings.Rig.Framing.IsEnabled == true)
    {
        return CameraStatus::InvalidInput;
    }
    CameraComfortTrial next;
    next.mSettings = settings;
    next.mSettings.Impulse.EventId = IMPULSE_EVENT;
    next.mSettings.Impulse.WorldRevision = 0;
    if (settings.HasImpulse == true)
    {
        // Check the impulse now, so a run cannot fail at its impulse tick.
        CameraDirector probe;
        if (probe.AddImpulse(next.mSettings.Impulse) != CameraStatus::Success)
        {
            return CameraStatus::InvalidInput;
        }
    }
    const CameraStatus rigStatus = next.mDirector.SetBaseRig(
    {
        .Definition = settings.Rig,
        .BindingId = TARGET_BINDING,
    });
    if (rigStatus != CameraStatus::Success)
    {
        return rigStatus;
    }
    const CameraStatus comfortStatus = next.mDirector.TrySetComfort(settings.Comfort);
    if (comfortStatus != CameraStatus::Success)
    {
        return comfortStatus;
    }
    next.mPreviousWorld = settings.StartWorld;
    next.mCurrentWorld = settings.StartWorld;
    next.mReport.Event = CameraTrialEvent::Travel;
    next.mReport.TargetWorld = settings.StartWorld;
    next.mReport.View = settings.StartView;
    next.mIsRunning = true;
    *this = next;
    return CameraStatus::Success;
}

CameraStatus CameraComfortTrial::TrySetComfort(const CameraComfortSettings& settings) noexcept
{
    return mDirector.TrySetComfort(settings);
}

CameraStatus CameraComfortTrial::tryCompleteTick() noexcept
{
    const uint64 tick = mReport.Tick;
    if (tick >= CAMERA_TRIAL_LOOK_TICK && tick < CAMERA_TRIAL_LOOK_END_TICK)
    {
        // The recorded input turns the player's look. Travel already changed at the turn tick.
        const CameraStatus status = TryAdvanceControlView(mReport.View,
                                                          { .PointerDelta = {LOOK_POINTER_PER_TICK, 0} },
                                                          {},
                                                          TICK_SECONDS,
                                                          mReport.View);
        if (status != CameraStatus::Success)
        {
            return status;
        }
        ++mReport.LookTicks;
    }
    const float64 heading =
        static_cast<float64>(mSettings.StartView.Yaw) + (tick >= CAMERA_TRIAL_TURN_TICK ? math::kHalfPi : 0.0);
    const float64 step = static_cast<float64>(mSettings.SpeedPerSecond) * TICK_SECONDS;
    mPreviousWorld = mCurrentWorld;
    mCurrentWorld = mCurrentWorld + math::Vector3d{-math::Sin(heading), 0, -math::Cos(heading)} * step;
    if (tick == CAMERA_TRIAL_ACTION_TICK)
    {
        mReport.HasAction = true;
        mReport.ActionView = mReport.View;
        mReport.ActionOriginWorld = mCurrentWorld;
    }
    if (tick == CAMERA_TRIAL_IMPULSE_TICK && mSettings.HasImpulse == true)
    {
        const CameraStatus status = mDirector.AddImpulse(mSettings.Impulse);
        if (status != CameraStatus::Success)
        {
            return status;
        }
    }
    mReport.Tick = tick + 1;
    mReport.Event = GetEvent(mReport.Tick);
    return CameraStatus::Success;
}

void CameraComfortTrial::measure(const CameraDirectorTrace& trace,
                                 math::Vector3d targetWorld,
                                 float32 viewportAspect) noexcept
{
    if (trace.CutReason != CameraCutReason::None && trace.CutReason != CameraCutReason::FirstPublication)
    {
        ++mReport.CutCount;
        mReport.LastCut = trace.CutReason;
    }
    if (trace.IsEffectSuppressed == true)
    {
        ++mReport.SuppressedEffectCount;
    }
    const math::Vector3& pivotOffset = mSettings.Rig.Orbit.PivotOffset;
    const math::Vector3d pivotWorld = targetWorld + math::Vector3d{static_cast<float64>(pivotOffset.X),
                                                                   static_cast<float64>(pivotOffset.Y),
                                                                   static_cast<float64>(pivotOffset.Z)};
    CameraImagePoint image;
    const bool isProjected =
        TryProjectCameraPoint(trace.Stable.Pose, trace.Stable.Lens, viewportAspect, pivotWorld, image);
    if (mHasReference == false)
    {
        mHasReference = isProjected;
        mReferenceImage = {static_cast<float32>(image.X), static_cast<float32>(image.Y)};
    }
    if (mReport.Tick <= CAMERA_TRIAL_TURN_TICK)
    {
        return;
    }
    mSecondsSinceTurn += trace.AppliedDeltaSeconds;
    const float64 displacement = math::Length(math::Vector3d{image.X - static_cast<float64>(mReferenceImage.X),
                                                             image.Y - static_cast<float64>(mReferenceImage.Y),
                                                             0});
    if (isProjected == true)
    {
        mReport.PeakDisplacement = math::Max(mReport.PeakDisplacement, displacement);
    }
    // A target behind the eye has no image position, and it is not framed.
    mReport.IsInsideBand = isProjected == true && displacement <= static_cast<float64>(mSettings.FramingBand);
    if (mReport.IsInsideBand == false)
    {
        mReport.SettleSeconds = mSecondsSinceTurn;
    }
}

CameraStatus CameraComfortTrial::TryAdvance(float64 deltaSeconds,
                                            float32 viewportAspect,
                                            const CameraCollisionQueries* queriesOrNull,
                                            CameraSample& outSample,
                                            CameraDirectorTrace* traceOrNull) noexcept
{
    if (mIsRunning == false)
    {
        return CameraStatus::NoSelection;
    }
    if (math::IsFinite(deltaSeconds) == false || deltaSeconds < 0 || math::IsFinite(viewportAspect) == false ||
        viewportAspect <= 0)
    {
        return CameraStatus::InvalidInput;
    }
    // Everything advances on a copy, committed only with an accepted camera.
    CameraComfortTrial next = *this;
    const float64 applied = math::Min(deltaSeconds, static_cast<float64>(DEFAULT_CAMERA_MAXIMUM_DELTA_SECONDS));
    next.mTickRemainderSeconds += applied;
    while (next.mTickRemainderSeconds >= TICK_SECONDS && next.mReport.Tick < CAMERA_TRIAL_END_TICK)
    {
        next.mTickRemainderSeconds -= TICK_SECONDS;
        const CameraStatus status = next.tryCompleteTick();
        if (status != CameraStatus::Success)
        {
            return status;
        }
    }
    const float64 alpha = math::Min(next.mTickRemainderSeconds / TICK_SECONDS, 1.0);
    const CameraTargetSample target
    {
        .Position = next.mPreviousWorld + (next.mCurrentWorld - next.mPreviousWorld) * alpha,
        .BindingId = TARGET_BINDING,
    };
    const uint64 tick = next.mReport.Tick;
    CameraSample sample;
    CameraDirectorTrace trace;
    const CameraStatus status = next.mDirector.TryUpdate(
        {
            .PreviousTick = tick == 0 ? 0 : tick - 1,
            .CurrentTick = tick,
            .RenderAlpha = static_cast<float32>(alpha),
            .DeltaSeconds = applied,
            .Control = next.mReport.View,
            .Targets = {&target, 1},
            .CollisionQueriesOrNull = queriesOrNull,
            .ViewportAspect = viewportAspect,
        },
        sample,
        &trace);
    if (status != CameraStatus::Success)
    {
        return status;
    }
    next.mReport.TargetWorld = target.Position;
    next.measure(trace, target.Position, viewportAspect);
    next.mIsRunning = next.mReport.Event != CameraTrialEvent::Finished;
    *this = next;
    outSample = sample;
    if (traceOrNull != nullptr)
    {
        *traceOrNull = trace;
    }
    return CameraStatus::Success;
}

void CameraComfortTrial::Stop() noexcept
{
    if (mIsRunning == true)
    {
        mIsRunning = false;
        mReport.IsStopped = true;
    }
}

bool CameraComfortTrial::IsRunning() const noexcept
{
    return mIsRunning;
}

const CameraTrialReport& CameraComfortTrial::GetReport() const noexcept
{
    return mReport;
}
} // namespace ludus::gameplay::camera
