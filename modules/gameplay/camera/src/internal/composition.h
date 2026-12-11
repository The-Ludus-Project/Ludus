#pragma once

#include <ludus/gameplay/camera/director.hpp>

namespace ludus::gameplay::camera
{
[[nodiscard]] bool AreFramingParametersValid(const CameraFramingParameters& parameters,
                                             const CameraLens& lens) noexcept;
[[nodiscard]] CameraStatus ValidateFramingTargets(foundation::BorrowedView<const CameraFramingTarget> targets,
                                                  foundation::float32 aspect) noexcept;
void FitCameraFraming(const CameraFramingParameters& parameters,
                      const CameraFrameInput& input,
                      CameraSample& inoutSample) noexcept;
[[nodiscard]] CameraFramingTrace MeasureCameraFraming(const CameraFramingParameters& parameters,
                                                      const CameraFrameInput& input,
                                                      const CameraSample& stable) noexcept;
} // namespace ludus::gameplay::camera
