#pragma once

/// @file
/// @brief Bounded choice between authored views of one framed group: screen order and target visibility.
///
/// The director frames one nominal view. When a shot also needs a left-right order or an unobstructed view of its
/// subjects, the game lists a few nominal views, lets TrySelectCameraFraming choose one and gives that nominal to
/// the director. The director still owns transitions, collision and final safety.
/// See "Choosing between framed views" in docs/architecture/camera-systems.md.

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/gameplay/camera/composition.hpp>
#include <ludus/gameplay/camera/visibility.hpp>

namespace ludus::gameplay::camera
{
class CameraCollisionQueries;

/// Maximum number of nominal views compared by one selection.
inline constexpr foundation::usize MAX_CAMERA_FRAMING_CANDIDATES = 4;
/// Incumbent index of a selection without an accepted view to keep.
inline constexpr foundation::usize NO_CAMERA_FRAMING_CANDIDATE = MAX_CAMERA_FRAMING_CANDIDATES;
/// Default CameraFramingSelectionInput::OrderTolerance in image heights.
inline constexpr foundation::float32 DEFAULT_CAMERA_ORDER_TOLERANCE = 0.02F;

/// Required horizontal order of the first two framing targets, compared by their projected centers.
enum class CameraScreenOrder : foundation::uint8
{
    /// No order; fitting alone decides.
    Any,
    /// The first target's center is left of the second's.
    FirstLeftOfSecond,
    /// The first target's center is right of the second's.
    FirstRightOfSecond,
};

/// Whether a framed view meets the shot, or the requirement it lost.
enum class CameraFramingOutcome : foundation::uint8
{
    /// Every requirement is met.
    Accepted,
    /// The group fits in the required order, but too little of the visibility regions is seen.
    Occluded,
    /// The group fits in the required order, but the casts ended or failed before enough weight was proven visible.
    VisibilityUnknown,
    /// The group fits, but the first two targets are not in the required order.
    OrderReversed,
    /// The group does not fit; CameraFramingTrace::Limit names the cause.
    FramingLimited,
};

/// One group framing choice, borrowed for the call.
struct CameraFramingSelectionInput final
{
    /// One to MAX_CAMERA_FRAMING_CANDIDATES valid nominal views in order of preference. An index must keep meaning
    /// the same side or shoulder between calls, because the incumbent is an index.
    foundation::BorrowedView<const CameraSample> NominalViews{nullptr, 0};
    /// Enabled framing applied to every nominal view.
    CameraFramingParameters Framing{};
    /// One to MAX_CAMERA_FRAMING_TARGETS spheres; an order needs at least two.
    foundation::BorrowedView<const CameraFramingTarget> Targets{nullptr, 0};
    /// Finite positive drawable width divided by height.
    foundation::float32 ViewportAspect = 0;
    /// Required order of the first two targets.
    CameraScreenOrder Order = CameraScreenOrder::Any;
    /// Finite nonnegative distance in image heights by which the incumbent alone may reverse the order. Targets that
    /// waver about a shared column then do not alternate sides.
    foundation::float32 OrderTolerance = DEFAULT_CAMERA_ORDER_TOLERANCE;
    /// Regions to measure from every framed view. Empty skips the measurement.
    foundation::BorrowedView<const CameraVisibilityTarget> VisibilityTargets{nullptr, 0};
    /// Occluder snapshot, required with visibility targets. Its filter excludes the targets' own colliders.
    const CameraCollisionQueries* QueriesOrNull = nullptr;
    /// Fraction of the region weight in [0, 1] an accepted view must prove visible. Zero only reports visibility.
    foundation::float32 MinimumVisibleWeight = 0;
    /// Index of the view currently shown, or NO_CAMERA_FRAMING_CANDIDATE.
    foundation::usize Incumbent = NO_CAMERA_FRAMING_CANDIDATE;
};

/// Evidence for one nominal view. Fit, order and visibility stay separate measurements.
struct CameraFramingCandidate final
{
    /// Whether the view meets the shot.
    CameraFramingOutcome Outcome = CameraFramingOutcome::FramingLimited;
    /// Framed view, valid and drawable for every outcome.
    CameraSample Sample{};
    /// Projected fit of Sample.
    CameraFramingTrace Framing{};
    /// Whether the order holds, within the tolerance for the incumbent; always true for CameraScreenOrder::Any.
    bool IsOrderMet = false;
    /// Visible weight from Sample's eye; Disabled without visibility targets.
    CameraVisibilityMeasurement Visibility{};
};

/// Chosen view and the evidence for every candidate.
struct CameraFramingSelection final
{
    /// Index of the chosen nominal view.
    foundation::usize Index = NO_CAMERA_FRAMING_CANDIDATE;
    /// Whether a valid incumbent was replaced. Enter the new side with a cut.
    bool HasSwitched = false;
    /// Number of valid Candidates entries.
    foundation::usize CandidateCount = 0;
    /// Evidence in the order of the nominal views.
    foundation::StaticArray<CameraFramingCandidate, MAX_CAMERA_FRAMING_CANDIDATES> Candidates{};
};

/// Fit a group from one nominal view with the director's composition step. No collision, damping or history.
/// @param nominalView Valid view whose orientation is kept.
/// @param framing Enabled framing valid for the view's lens.
/// @param targets One to MAX_CAMERA_FRAMING_TARGETS spheres, borrowed for this call.
/// @param viewportAspect Finite positive drawable width divided by height.
/// @param outSample Replaced only on Success with the framed view.
/// @param outTrace Replaced only on Success; FramingLimited is a successful evaluation.
/// @return InvalidInput, MissingTarget or CapacityExceeded for malformed input. No allocation.
[[nodiscard]] CameraStatus TryFitCameraFraming(const CameraSample& nominalView,
                                               const CameraFramingParameters& framing,
                                               foundation::BorrowedView<const CameraFramingTarget> targets,
                                               foundation::float32 viewportAspect,
                                               CameraSample& outSample,
                                               CameraFramingTrace& outTrace) noexcept;

/// Turn a nominal view about the vertical through the weighted mean target center, keeping its distance and height.
///
/// The line joining two targets divides the level views around them into two sides that show opposite left-right
/// orders. Half a turn gives the representative of the other side; a smaller turn gives a lateral view.
/// @param nominalView Valid view to turn.
/// @param targets One to MAX_CAMERA_FRAMING_TARGETS valid spheres, borrowed for this call.
/// @param yawRadians Finite turn, positive counter-clockwise seen from above.
/// @param outView Replaced only on Success. Differs from nominalView in its pose alone.
/// @return InvalidInput, MissingTarget, CapacityExceeded or OutOfRange; failure preserves outView. No allocation.
[[nodiscard]] CameraStatus TryTurnFramingView(const CameraSample& nominalView,
                                              foundation::BorrowedView<const CameraFramingTarget> targets,
                                              foundation::float32 yawRadians,
                                              CameraSample& outView) noexcept;

/// Frame every nominal view and choose one.
///
/// An accepted incumbent stays, so small target motion never changes the side. Otherwise the first accepted view in
/// preference order wins. When none is accepted the incumbent stays as the drawable fallback; without one, the view
/// that lost the least important requirement wins (visibility, then order, then fit). The chosen candidate's outcome
/// is the reason to report. Gameplay aim is never read or written.
/// @param input Views, targets and requirements, borrowed for this call.
/// @param outSelection Replaced only on Success, including when no view is accepted.
/// @return InvalidInput (malformed values, an order with fewer than two targets, or visibility targets without
/// queries), MissingTarget or CapacityExceeded. Failure preserves outSelection. No allocation; at most
/// MAX_CAMERA_VISIBILITY_CASTS_PER_EYE casts per view.
[[nodiscard]] CameraStatus TrySelectCameraFraming(const CameraFramingSelectionInput& input,
                                                  CameraFramingSelection& outSelection) noexcept;
} // namespace ludus::gameplay::camera
