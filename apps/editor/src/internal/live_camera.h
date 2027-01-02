#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/gameplay/camera/tracking.hpp>

namespace ludus::editor
{
/// Latest authenticated measurement on the host clock. Holds also counts loss
/// and recovery transitions that occurred between two GUI frames.
struct LiveMeasurement final
{
    gameplay::camera::TrackingSample Sample;
    foundation::uint64 NowUs = 0;
    foundation::uint64 Holds = 0;
    foundation::uint64 UncertaintyUs = 0;
};

/// Presentation only. Calibration is explicit, including after a disconnect.
/// No authored entity or document is held by this binding.
class LiveCamera final
{
public:
    [[nodiscard]] bool Calibrate(const gameplay::camera::CameraSample& primary,
                                 foundation::uint64 worldId,
                                 const LiveMeasurement& measurement) noexcept;
    /// Anchor at the last displayed frame, preserving the dedicated output on a new grant.
    [[nodiscard]] bool Rebase(const gameplay::camera::CameraSample& held,
                              foundation::uint64 worldId,
                              const LiveMeasurement& measurement) noexcept;
    [[nodiscard]] bool Present(const LiveMeasurement& measurement,
                               foundation::uint64 worldId,
                               gameplay::camera::CameraSample& outShot) noexcept;
    /// Displacement of the published shot in the starting camera frame (+X right, +Y up, -Z forward).
    [[nodiscard]] foundation::math::Vector3 GetShotOffset(const gameplay::camera::CameraSample& shot) const noexcept;
    void Hold() noexcept;
    /// Device-to-camera mount chosen by the last calibration, for recording.
    [[nodiscard]] LUDUS_INLINE const gameplay::camera::CameraPose& GetLensToDevice() const noexcept
    {
        return mLensToDevice;
    }
    [[nodiscard]] LUDUS_INLINE bool IsTracking() const noexcept
    {
        return mIsTracking;
    }

private:
    gameplay::camera::TrackedCamera mCamera;
    LiveMeasurement mLast;
    gameplay::camera::CameraPose mAnchor;
    gameplay::camera::CameraPose mLensToDevice;
    foundation::uint64 mPrimaryOutputId = 0;
    bool mIsTracking = false;
};
} // namespace ludus::editor
