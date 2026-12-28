#pragma once

/// @file
/// @brief Optional target visibility: bounded, weighted probes that report how much of a target an eye sees.
///
/// Visibility is a soft quality measurement. The body, movement and near-plane checks in collision.hpp stay
/// authoritative; nothing here can reject a safe pose, authorize an unsafe one or delay a clearance correction.
/// See "Target visibility and scored recovery" in docs/architecture/camera-systems.md.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/camera.hpp>

namespace ludus::gameplay::camera
{
class CameraCollisionQueries;

/// Maximum number of target regions measured by one update, for example head and torso.
inline constexpr foundation::usize MAX_CAMERA_VISIBILITY_TARGETS = 4;
/// Casts spent on one region with a positive radius; a region with zero radius is a point and takes one.
inline constexpr foundation::usize CAMERA_VISIBILITY_SAMPLES_PER_TARGET = 4;
/// Upper bound on visibility casts in one eye measurement.
inline constexpr foundation::usize MAX_CAMERA_VISIBILITY_CASTS_PER_EYE =
    MAX_CAMERA_VISIBILITY_TARGETS * CAMERA_VISIBILITY_SAMPLES_PER_TARGET;
/// Radius, in world units, of the thin sphere swept along each visibility segment.
inline constexpr foundation::float64 CAMERA_VISIBILITY_CAST_RADIUS = 1.0e-3;
/// Default fraction of the target weight that should stay visible.
inline constexpr foundation::float32 DEFAULT_CAMERA_VISIBLE_WEIGHT_TARGET = 0.75F;
/// Default cost of one image height of composition error. The three defaults rank candidates that see equally much
/// and rarely outweigh missing visible weight; raise them to hold the controlled shot through a larger loss.
inline constexpr foundation::float32 DEFAULT_CAMERA_COMPOSITION_COST = 0.1F;
/// Default cost of one boom length of deviation from the controlled eye.
inline constexpr foundation::float32 DEFAULT_CAMERA_CONTROL_DEVIATION_COST = 0.05F;
/// Default cost of one boom length of travel from the last accepted eye.
inline constexpr foundation::float32 DEFAULT_CAMERA_TRAVEL_COST = 0.05F;

/// One game-resolved target region from the same presentation extraction as the followed target.
struct CameraVisibilityTarget final
{
    /// Center in world units.
    foundation::math::Vector3d CenterWorld{};
    /// Finite nonnegative radius in world units. Zero probes the center with a single cast.
    foundation::float32 Radius = 0;
    /// Finite positive importance relative to the other regions of the same update; need not sum to one.
    foundation::float32 Weight = 1;
};

/// Cost per unit of each candidate score component. Finite and nonnegative; zero ignores the component.
struct CameraVisibilityCosts final
{
    /// Per unit of visible weight missing below TargetVisibleWeight.
    foundation::float32 Visibility = 1;
    /// Per image height of composition error.
    foundation::float32 Composition = DEFAULT_CAMERA_COMPOSITION_COST;
    /// Per desired boom length between the candidate and the controlled eye.
    foundation::float32 ControlDeviation = DEFAULT_CAMERA_CONTROL_DEVIATION_COST;
    /// Per desired boom length between the candidate and the last accepted eye.
    foundation::float32 Travel = DEFAULT_CAMERA_TRAVEL_COST;
    /// Exact memberwise comparison.
    [[nodiscard]] friend constexpr bool operator==(const CameraVisibilityCosts&,
                                                   const CameraVisibilityCosts&) = default;
};

/// Completion of the visibility stage. Only Complete measured every sample.
enum class CameraVisibilityStatus : foundation::uint8
{
    /// The rig did not enable the stage.
    Disabled,
    /// The stage is enabled but the frame supplied no target regions.
    NoTargets,
    /// Every sample of the published eye was cast and the candidate search, when needed, finished.
    Complete,
    /// The cast allowance ran out. The solve kept its base or the best candidate it had already measured in full.
    Exhausted,
    /// The adapter failed a cast or an optional candidate check, with the same fallback as Exhausted.
    Unavailable,
};

/// How much of the target regions one eye sees. Fractions of the total authored weight.
struct CameraVisibilityMeasurement final
{
    /// Complete, Exhausted or Unavailable; NoTargets for an empty view.
    CameraVisibilityStatus Status = CameraVisibilityStatus::Disabled;
    /// Weight proven visible, in [0, 1]. A lower bound unless Status is Complete.
    foundation::float64 VisibleWeight = 0;
    /// Weight that was not measured, in [0, 1]. Never counted as visible.
    foundation::float64 UnknownWeight = 0;
    /// Adapter casts spent, including a failed one.
    foundation::usize CastCount = 0;
};

/// Measure the visible weight of target regions from one eye against an occluder snapshot.
///
/// A region with a positive radius is sampled at the area centroids of the four quadrants of the disc through its
/// center that faces the eye, each carrying a quarter of its weight. The quadrants are rotated against the image
/// axes, so a horizontal or vertical blocker edge crosses the samples one at a time. A sample is visible when a
/// CAMERA_VISIBILITY_CAST_RADIUS sweep from the eye to it is clear. This ignores whether the sample is inside the
/// image; composition measures that. The adapter's filter must exclude the target's own colliders.
/// @param eyePose Finite eye with a unit orientation, which only orients the sample pattern.
/// @param targets At most MAX_CAMERA_VISIBILITY_TARGETS valid regions, borrowed for this call.
/// @param queries Adapter borrowed for this call.
/// @param maximumCasts Casts this call may spend. Remaining samples become unknown weight.
/// @param outMeasurement Replaced only on Success.
/// @return Success even when casts run out or fail, which the measurement reports as unknown weight.
/// CapacityExceeded for too many regions and InvalidInput for a malformed pose, view or region; both preserve
/// outMeasurement. No allocation.
[[nodiscard]] CameraStatus TryMeasureCameraVisibility(const CameraPose& eyePose,
                                                      foundation::BorrowedView<const CameraVisibilityTarget> targets,
                                                      const CameraCollisionQueries& queries,
                                                      foundation::usize maximumCasts,
                                                      CameraVisibilityMeasurement& outMeasurement) noexcept;
} // namespace ludus::gameplay::camera
