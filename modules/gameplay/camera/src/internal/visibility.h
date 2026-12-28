#pragma once

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/gameplay/camera/collision.hpp>

namespace ludus::gameplay::camera
{
/// Whether an adapter's sweep answer is well formed. A malformed answer is unavailable, never clear.
[[nodiscard]] bool IsSweepResultValid(const CameraSweepResult& result) noexcept;

/// Whether an orientation is finite and unit within the tolerance of ValidateCameraSample.
[[nodiscard]] bool IsUnitOrientation(const foundation::math::Quaternion& orientation) noexcept;

[[nodiscard]] bool AreVisibilityParametersValid(const CameraVisibilityParameters& parameters) noexcept;

[[nodiscard]] CameraStatus
ValidateVisibilityTargets(foundation::BorrowedView<const CameraVisibilityTarget> targets) noexcept;

/// Whether known visible weight reaches the authored target, within rounding of the authored float32 weights.
[[nodiscard]] bool IsVisibleWeightMet(const CameraVisibilityParameters& parameters,
                                      foundation::float64 visibleWeight) noexcept;

/// Measure validated, nonempty targets from a valid pose.
[[nodiscard]] CameraVisibilityMeasurement
MeasureVisibility(const CameraPose& eyePose,
                  foundation::BorrowedView<const CameraVisibilityTarget> targets,
                  const CameraCollisionQueries& queries,
                  foundation::usize maximumCasts) noexcept;

/// Score one safe candidate eye from its completed measurement.
[[nodiscard]] CameraCandidateScore ScoreCandidate(const CameraCollisionInput& input,
                                                  const CameraCollisionState& previous,
                                                  CameraCollisionCandidate candidate,
                                                  foundation::math::Vector3d eyeWorld,
                                                  foundation::float64 visibleWeight) noexcept;
} // namespace ludus::gameplay::camera
