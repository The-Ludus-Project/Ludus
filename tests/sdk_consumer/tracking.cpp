#include <ludus/foundation/base/types.h>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/gameplay/camera/tracked_shot.hpp>
#include <ludus/gameplay/camera/tracking.hpp>

bool ExerciseInstalledTracking() noexcept
{
    using namespace ludus::gameplay::camera;
    constexpr ludus::foundation::uint64 STEP_US = 40000;
    constexpr ludus::foundation::uint64 QUARTER_US = 2000000;
    constexpr ludus::foundation::uint64 LOOP_US = 8000000;
    TrackedCamera session;
    const TrackingBinding binding{};
    if (session.Start(binding, MakeTrackingReplaySample({}, 0)) != CameraStatus::Success)
    {
        return false;
    }
    TrackedShot shot;
    if (shot.Start(session.GetView(), 0) != CameraStatus::Success ||
        shot.SetMotion({ .Scale = 10, .Locks = { .IsPanLocked = true } }) != CameraStatus::Success)
    {
        return false;
    }
    CameraSample view;
    CameraSample framed;
    for (ludus::foundation::uint64 timeUs = STEP_US; timeUs <= LOOP_US; timeUs += STEP_US)
    {
        if (session.Submit(MakeTrackingReplaySample({}, timeUs)) != CameraStatus::Success ||
            session.Present({binding.WorldId, timeUs}, view) != CameraStatus::Success ||
            view.OutputId != binding.OutputId || view.Lens != binding.Start.Lens ||
            shot.Evaluate(view, { .TimeUs = timeUs }, framed) != CameraStatus::Success ||
            (timeUs == QUARTER_US && (view.Pose.Position.X != 1.5 || framed.Pose.Position.X != 15 ||
                                      framed.Pose.Orientation != binding.Start.Pose.Orientation)))
        {
            return false;
        }
    }
    return view.Pose == binding.Start.Pose && framed.Pose == binding.Start.Pose;
}
