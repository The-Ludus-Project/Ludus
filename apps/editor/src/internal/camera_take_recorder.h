#pragma once

#include "internal/live_camera.h"

#include <ludus/content/sequence_content/camera_take.h>
#include <ludus/foundation/base/core.h>

#include <string_view>

namespace ludus::editor
{
/// Collects the device poses behind a live tracked shot as a camera take.
///
/// It keeps each measured pose with its own capture time and the mount of its calibration, not the displayed shot, so
/// the take can be converted again with another scale or stabilization. Call it from the thread that owns LiveCamera.
class CameraTakeRecorder final
{
public:
    /// Begin an empty take. An earlier unsaved take is discarded.
    /// @return False when a name does not fit the format.
    [[nodiscard]] bool Start(std::string_view device, std::string_view method) noexcept;
    /// Note the calibration that later poses use, also when one already exists as recording starts.
    /// @return False when the take holds no more calibrations; recording has stopped.
    [[nodiscard]] bool Calibrate(const gameplay::camera::CameraPose& lensToDevice) noexcept;
    /// Keep the pose behind a presented shot. A pose already kept is ignored.
    /// @param shot View presented for this measurement. The first one becomes the take's starting shot.
    /// @return False when the take is full; recording has stopped and the take so far is usable.
    [[nodiscard]] bool Record(const LiveMeasurement& measurement, const gameplay::camera::CameraSample& shot) noexcept;
    /// Note that no pose after the last one is usable until the next calibration.
    void Lose() noexcept;
    /// Note a measured lens position at a capture time, in metres from the starting view: right, up, backward.
    /// @return False before the first pose, for a time not after the last mark, or when the take holds no more marks.
    [[nodiscard]] bool Mark(foundation::uint64 captureUs, const foundation::math::Vector3d& lensToStart) noexcept;
    void Stop() noexcept;
    [[nodiscard]] LUDUS_INLINE bool IsRecording() const noexcept
    {
        return mIsRecording;
    }
    /// Capture time of the last kept sample, or zero.
    [[nodiscard]] foundation::uint64 GetLastCaptureUs() const noexcept;
    [[nodiscard]] const content::sequence_content::CameraTake& GetTake() const noexcept;

private:
    content::sequence_content::CameraTake mTake;
    bool mIsRecording = false;
};
} // namespace ludus::editor
