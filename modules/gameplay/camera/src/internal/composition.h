#pragma once

#include <ludus/gameplay/camera/director.hpp>

namespace ludus::gameplay::camera
{
[[nodiscard]] bool AreFramingParametersValid(const CameraFramingParameters& parameters,
                                             const CameraLens& lens) noexcept;
[[nodiscard]] CameraStatus ValidateFramingTargets(foundation::BorrowedView<const CameraFramingTarget> targets,
                                                  foundation::float32 aspect) noexcept;
/// Compose the nominal view inoutSample. Returns what prevented a fit, or None when the composed view fits.
[[nodiscard]] CameraFramingLimit FitCameraFraming(const CameraFramingParameters& parameters,
                                                  const CameraFrameInput& input,
                                                  CameraSample& inoutSample) noexcept;
/// Project the group from the accepted view. A view that no longer fits after fitLimit was None lost its fit to
/// collision.
[[nodiscard]] CameraFramingTrace MeasureCameraFraming(const CameraFramingParameters& parameters,
                                                      const CameraFrameInput& input,
                                                      const CameraSample& stable,
                                                      CameraFramingLimit fitLimit) noexcept;

/// Point in image heights relative to the image center, X right and Y down.
struct CameraImagePoint final
{
    foundation::float64 X = 0;
    foundation::float64 Y = 0;
};

/// Project a world point through a valid pose and lens. Returns false, leaving outPoint unchanged, for a point at or
/// behind a perspective eye or a nonfinite projection.
[[nodiscard]] bool TryProjectCameraPoint(const CameraPose& pose,
                                         const CameraLens& lens,
                                         foundation::float32 aspect,
                                         foundation::math::Vector3d pointWorld,
                                         CameraImagePoint& outPoint) noexcept;
} // namespace ludus::gameplay::camera
