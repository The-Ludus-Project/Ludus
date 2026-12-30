// The comfort route compared between settings: only the setting under test may change, and only in presentation.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/camera/comfort_trial.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace ludus::gameplay::camera;
namespace math = ludus::foundation::math;
using ludus::foundation::float32;
using ludus::foundation::float64;
using ludus::foundation::StaticArray;
using ludus::foundation::uint32;
using ludus::foundation::usize;

namespace
{
constexpr float32 ASPECT = 16.0F / 9.0F;
constexpr float64 FRAME_SECONDS = 1.0 / 60.0;
constexpr float64 TOLERANCE = 1.0e-5;
constexpr float32 FOLLOW_LAG_SECONDS = 0.25F;
constexpr float32 REDUCED_ROLL = 0.25F;
/// More updates than any run below needs.
constexpr usize MAX_UPDATES = 2000;

CameraTrialSettings MakeSettings()
{
    CameraTrialSettings settings;
    settings.Rig.Recipe = CameraRecipe::Orbit;
    settings.Rig.Orbit.ArmLength = 5;
    settings.Rig.Lens = { .Projection = CameraProjection::PerspectiveInfinite, .VerticalFov = 0.9F, .NearPlane = 0.1F };
    settings.Impulse = { .DurationSeconds = 0.5F, .RotationLocal = {0, 0, 0.12F} };
    return settings;
}

CameraTrialReport RunRoute(const CameraTrialSettings& settings, float64 frameSeconds)
{
    CameraComfortTrial trial;
    REQUIRE(trial.TryStart(settings) == CameraStatus::Success);
    CameraSample sample;
    for (usize update = 0; update < MAX_UPDATES && trial.IsRunning() == true; ++update)
    {
        REQUIRE(trial.TryAdvance(frameSeconds, ASPECT, nullptr, sample) == CameraStatus::Success);
    }
    REQUIRE(trial.GetReport().Event == CameraTrialEvent::Finished);
    return trial.GetReport();
}

void CheckSameOutcome(const CameraTrialReport& left, const CameraTrialReport& right)
{
    CHECK(left.Tick == right.Tick);
    CHECK(left.LookTicks == right.LookTicks);
    CHECK(left.View.Yaw == right.View.Yaw);
    CHECK(left.View.Pitch == right.View.Pitch);
    CHECK(left.HasAction == right.HasAction);
    CHECK(left.ActionView.Yaw == right.ActionView.Yaw);
    CHECK(left.ActionOriginWorld == right.ActionOriginWorld);
}
} // namespace

TEST_CASE("Reduced roll changes only the roll of the comfort route", "[camera]")
{
    constexpr usize RUN_COUNT = 3;
    CameraTrialSettings settings = MakeSettings();
    StaticArray<CameraComfortTrial, RUN_COUNT> trials{};
    REQUIRE(trials[0].TryStart(settings) == CameraStatus::Success);
    settings.Comfort.Roll = REDUCED_ROLL;
    REQUIRE(trials[1].TryStart(settings) == CameraStatus::Success);
    settings.HasImpulse = false;
    REQUIRE(trials[2].TryStart(settings) == CameraStatus::Success);
    uint32 rolledUpdates = 0;
    while (trials[0].IsRunning() == true)
    {
        StaticArray<CameraSample, RUN_COUNT> samples{};
        StaticArray<CameraDirectorTrace, RUN_COUNT> traces{};
        for (usize run = 0; run < RUN_COUNT; ++run)
        {
            REQUIRE(trials[run].TryAdvance(FRAME_SECONDS, ASPECT, nullptr, samples[run], &traces[run]) ==
                    CameraStatus::Success);
        }
        REQUIRE(traces[1].Stable == traces[0].Stable);
        REQUIRE(traces[2].Stable == traces[0].Stable);
        REQUIRE(samples[2] == traces[0].Stable);
        const auto getRoll = [&samples](usize run) {
            // A level camera's right axis has no vertical part, so its height is the sine of the roll.
            return math::Rotate(samples[run].Pose.Orientation, math::Vector3{1, 0, 0}).Y;
        };
        for (usize run = 0; run < 2; ++run)
        {
            REQUIRE(samples[run].Pose.Position == traces[0].Stable.Pose.Position);
            REQUIRE(samples[run].Lens == traces[0].Stable.Lens);
            const math::Vector3 forward = math::Rotate(samples[run].Pose.Orientation, math::Vector3{0, 0, -1});
            const math::Vector3 stable = math::Rotate(traces[0].Stable.Pose.Orientation, math::Vector3{0, 0, -1});
            REQUIRE(static_cast<float64>(math::Length(forward - stable)) < TOLERANCE);
        }
        if (math::Abs(getRoll(0)) > 0.01F)
        {
            ++rolledUpdates;
            REQUIRE(trials[0].GetReport().Event == CameraTrialEvent::Impulse);
            REQUIRE(math::Abs(getRoll(1) / getRoll(0) - REDUCED_ROLL) < 0.01F);
        }
    }
    CHECK(rolledUpdates > 5);
    CheckSameOutcome(trials[0].GetReport(), trials[1].GetReport());
    CheckSameOutcome(trials[0].GetReport(), trials[2].GetReport());
    CHECK(trials[0].GetReport().Tick == CAMERA_TRIAL_END_TICK);
}

TEST_CASE("Follow lag moves the target in the image without touching look or action", "[camera]")
{
    CameraTrialSettings settings = MakeSettings();
    const CameraTrialReport immediate = RunRoute(settings, FRAME_SECONDS);
    settings.Rig.Damping.PivotSmoothTimeSeconds = FOLLOW_LAG_SECONDS;
    const CameraTrialReport lagged = RunRoute(settings, FRAME_SECONDS);
    CheckSameOutcome(immediate, lagged);
    // The recorded look is a quarter turn, applied once.
    CHECK(static_cast<float64>(math::Abs(immediate.View.Yaw - math::kHalfPiF)) < TOLERANCE);
    CHECK(immediate.LookTicks == CAMERA_TRIAL_LOOK_END_TICK - CAMERA_TRIAL_LOOK_TICK);
    CHECK(immediate.PeakDisplacement < TOLERANCE);
    CHECK(immediate.SettleSeconds == 0);
    CHECK(lagged.PeakDisplacement > static_cast<float64>(DEFAULT_CAMERA_TRIAL_BAND));
    CHECK(lagged.SettleSeconds > 0);
    CHECK(lagged.IsInsideBand == true);
    CHECK(immediate.CutCount == 0);
    CHECK(lagged.CutCount == 0);
    CHECK(lagged.LastCut == CameraCutReason::None);

    for (const float64 rate : {30.0, 90.0, 144.0})
    {
        const CameraTrialReport other = RunRoute(settings, 1.0 / rate);
        CheckSameOutcome(lagged, other);
        CHECK(math::Abs(other.PeakDisplacement - lagged.PeakDisplacement) < 0.01);
        CHECK(math::Abs(other.SettleSeconds - lagged.SettleSeconds) < 0.06);
    }
}

TEST_CASE("Stopping the comfort route keeps the event that was in progress", "[camera]")
{
    CameraTrialSettings settings = MakeSettings();
    CameraComfortTrial trial;
    CameraSample sample;
    CHECK(trial.TryAdvance(FRAME_SECONDS, ASPECT, nullptr, sample) == CameraStatus::NoSelection);
    REQUIRE(trial.TryStart(settings) == CameraStatus::Success);
    while (trial.GetReport().Tick < CAMERA_TRIAL_IMPULSE_TICK + 1)
    {
        REQUIRE(trial.TryAdvance(FRAME_SECONDS, ASPECT, nullptr, sample) == CameraStatus::Success);
    }
    const CameraSample shown = sample;
    CHECK(trial.TryAdvance(-1, ASPECT, nullptr, sample) == CameraStatus::InvalidInput);
    CHECK(trial.TryAdvance(FRAME_SECONDS, 0, nullptr, sample) == CameraStatus::InvalidInput);
    CHECK(trial.TrySetComfort({ .Roll = -1 }) == CameraStatus::InvalidInput);
    CHECK(sample == shown);
    trial.Stop();
    CHECK(trial.IsRunning() == false);
    CHECK(trial.GetReport().IsStopped == true);
    CHECK(trial.GetReport().Event == CameraTrialEvent::Impulse);
    CHECK(trial.TryAdvance(FRAME_SECONDS, ASPECT, nullptr, sample) == CameraStatus::NoSelection);
    CHECK(sample == shown);

    settings.Impulse.DurationSeconds = -1;
    CHECK(trial.TryStart(settings) == CameraStatus::InvalidInput);
    settings.HasImpulse = false;
    CHECK(trial.TryStart(settings) == CameraStatus::Success);
    settings.Rig.Recipe = CameraRecipe::Fixed;
    CHECK(trial.TryStart(settings) == CameraStatus::InvalidInput);
    settings = MakeSettings();
    settings.SpeedPerSecond = 0;
    CHECK(trial.TryStart(settings) == CameraStatus::InvalidInput);
}
