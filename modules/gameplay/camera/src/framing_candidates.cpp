// Choice between a few authored views of one framed group.
//
// Thanks to Marc Christie and Jean-Marie Normand, "A Semantic Space Partitioning Approach to Virtual Camera
// Composition", Computer Graphics Forum 24(3), Eurographics 2005, https://doi.org/10.1111/j.1467-8659.2005.00849.x.
// Adopted: partition the views by a visual property and test one representative of each part, here the two sides of
// the line joining the targets. Departure: the game lists the representatives, and there is no search inside a part.
//
// Thanks to Shao-Kui Zhang et al., "SceneViewer: Automating Residential Photography in Virtual Environments",
// IEEE TVCG 29(12), Algorithm 3, https://cg.cs.tsinghua.edu.cn/course/vis/Shao-Kui/SceneViewer.pdf.
// Adopted: measure what a candidate camera position sees separately from where the targets project.

#include <ludus/gameplay/camera/framing_candidates.hpp>

#include "internal/composition.h"
#include "internal/visibility.h"

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::gameplay::camera
{
namespace math = foundation::math;
using foundation::BorrowedView;
using foundation::float32;
using foundation::float64;
using foundation::usize;

namespace
{
/// Slack for region weights whose normalized sum rounds just below an equal authored fraction.
constexpr float64 VISIBLE_WEIGHT_TOLERANCE = 1.0e-6;
/// Targets compared by a screen order.
constexpr usize ORDERED_TARGET_COUNT = 2;

[[nodiscard]] CameraStatus ValidateFraming(const CameraSample& nominalView,
                                           const CameraFramingParameters& framing) noexcept
{
    const CameraStatus status = ValidateCameraSample(nominalView);
    if (status != CameraStatus::Success)
    {
        return status;
    }
    return framing.IsEnabled == true && AreFramingParametersValid(framing, nominalView.Lens) == true
               ? CameraStatus::Success
               : CameraStatus::InvalidInput;
}

/// Frame a view whose inputs are already validated.
void FrameView(const CameraSample& nominalView,
               const CameraFramingParameters& framing,
               const CameraFrameInput& frame,
               CameraSample& outSample,
               CameraFramingTrace& outTrace) noexcept
{
    CameraSample sample = nominalView;
    const CameraFramingLimit limit = FitCameraFraming(framing, frame, sample);
    RefitCameraOptics(sample.Lens, sample.Optics);
    outTrace = MeasureCameraFraming(framing, frame, sample, limit);
    outSample = sample;
}

[[nodiscard]] bool IsOrderMet(CameraScreenOrder order,
                              float32 tolerance,
                              const CameraSample& sample,
                              const CameraFrameInput& frame) noexcept
{
    if (order == CameraScreenOrder::Any)
    {
        return true;
    }
    CameraImagePoint first;
    CameraImagePoint second;
    if (TryProjectCameraPoint(sample.Pose,
                              sample.Lens,
                              frame.ViewportAspect,
                              frame.FramingTargets[0].CenterWorld,
                              first) == false ||
        TryProjectCameraPoint(sample.Pose,
                              sample.Lens,
                              frame.ViewportAspect,
                              frame.FramingTargets[1].CenterWorld,
                              second) == false)
    {
        return false;
    }
    const float64 separation = order == CameraScreenOrder::FirstLeftOfSecond ? second.X - first.X : first.X - second.X;
    return separation > -static_cast<float64>(tolerance);
}

[[nodiscard]] CameraFramingOutcome GetOutcome(const CameraFramingCandidate& candidate,
                                              float32 minimumVisibleWeight) noexcept
{
    if (candidate.Framing.Status != CameraFramingStatus::Fits)
    {
        return CameraFramingOutcome::FramingLimited;
    }
    if (candidate.IsOrderMet == false)
    {
        return CameraFramingOutcome::OrderReversed;
    }
    const CameraVisibilityMeasurement& visibility = candidate.Visibility;
    if (minimumVisibleWeight == 0 || visibility.Status == CameraVisibilityStatus::Disabled ||
        visibility.VisibleWeight + VISIBLE_WEIGHT_TOLERANCE >= static_cast<float64>(minimumVisibleWeight))
    {
        return CameraFramingOutcome::Accepted;
    }
    return visibility.Status == CameraVisibilityStatus::Complete ? CameraFramingOutcome::Occluded
                                                                 : CameraFramingOutcome::VisibilityUnknown;
}

[[nodiscard]] CameraStatus ValidateSelection(const CameraFramingSelectionInput& input) noexcept
{
    if (input.NominalViews.GetSize() > MAX_CAMERA_FRAMING_CANDIDATES)
    {
        return CameraStatus::CapacityExceeded;
    }
    const CameraStatus targetStatus = ValidateFramingTargets(input.Targets, input.ViewportAspect);
    if (targetStatus != CameraStatus::Success)
    {
        return targetStatus;
    }
    const CameraStatus visibilityStatus = ValidateVisibilityTargets(input.VisibilityTargets);
    if (visibilityStatus != CameraStatus::Success)
    {
        return visibilityStatus;
    }
    if (input.NominalViews.IsValid() == false || input.NominalViews.IsEmpty() == true ||
        (input.Incumbent != NO_CAMERA_FRAMING_CANDIDATE && input.Incumbent >= input.NominalViews.GetSize()) ||
        (input.Order != CameraScreenOrder::Any && input.Targets.GetSize() < ORDERED_TARGET_COUNT) ||
        (input.VisibilityTargets.IsEmpty() == false && input.QueriesOrNull == nullptr) ||
        math::IsFinite(input.OrderTolerance) == false || input.OrderTolerance < 0 ||
        math::IsFinite(input.MinimumVisibleWeight) == false || input.MinimumVisibleWeight < 0 ||
        input.MinimumVisibleWeight > 1)
    {
        return CameraStatus::InvalidInput;
    }
    for (const CameraSample& nominalView : input.NominalViews)
    {
        const CameraStatus status = ValidateFraming(nominalView, input.Framing);
        if (status != CameraStatus::Success)
        {
            return status;
        }
    }
    return CameraStatus::Success;
}
} // namespace

CameraStatus TryFitCameraFraming(const CameraSample& nominalView,
                                 const CameraFramingParameters& framing,
                                 BorrowedView<const CameraFramingTarget> targets,
                                 float32 viewportAspect,
                                 CameraSample& outSample,
                                 CameraFramingTrace& outTrace) noexcept
{
    const CameraStatus targetStatus = ValidateFramingTargets(targets, viewportAspect);
    if (targetStatus != CameraStatus::Success)
    {
        return targetStatus;
    }
    const CameraStatus status = ValidateFraming(nominalView, framing);
    if (status != CameraStatus::Success)
    {
        return status;
    }
    FrameView(nominalView,
              framing,
              {
                  .ViewportAspect = viewportAspect,
                  .FramingTargets = targets,
              },
              outSample,
              outTrace);
    return CameraStatus::Success;
}

CameraStatus TryTurnFramingView(const CameraSample& nominalView,
                                BorrowedView<const CameraFramingTarget> targets,
                                float32 yawRadians,
                                CameraSample& outView) noexcept
{
    // The aspect does not take part in the turn; one satisfies the shared target validation.
    const CameraStatus targetStatus = ValidateFramingTargets(targets, 1);
    if (targetStatus != CameraStatus::Success)
    {
        return targetStatus;
    }
    const CameraStatus status = ValidateCameraSample(nominalView);
    if (status != CameraStatus::Success)
    {
        return status;
    }
    const float64 inverseCount = 1.0 / static_cast<float64>(targets.GetSize());
    math::Vector3d centerWorld{};
    for (const CameraFramingTarget& target : targets)
    {
        centerWorld = centerWorld + target.CenterWorld * inverseCount;
    }
    CameraSample view = nominalView;
    math::Quaternion turn;
    if (math::TryFromAxisAngle({0, 1, 0}, yawRadians, turn) != math::MathStatus::Success)
    {
        return CameraStatus::InvalidInput;
    }
    if (math::TryNormalize(turn * nominalView.Pose.Orientation, view.Pose.Orientation) != math::MathStatus::Success)
    {
        return CameraStatus::OutOfRange;
    }
    const float64 sine = math::Sin(static_cast<float64>(yawRadians));
    const float64 cosine = math::Cos(static_cast<float64>(yawRadians));
    const math::Vector3d offset = nominalView.Pose.Position - centerWorld;
    view.Pose.Position.X = centerWorld.X + offset.X * cosine + offset.Z * sine;
    view.Pose.Position.Z = centerWorld.Z + offset.Z * cosine - offset.X * sine;
    if (ValidateCameraSample(view) != CameraStatus::Success)
    {
        return CameraStatus::OutOfRange;
    }
    outView = view;
    return CameraStatus::Success;
}

CameraStatus TrySelectCameraFraming(const CameraFramingSelectionInput& input,
                                    CameraFramingSelection& outSelection) noexcept
{
    const CameraStatus status = ValidateSelection(input);
    if (status != CameraStatus::Success)
    {
        return status;
    }
    const CameraFrameInput frame{ .ViewportAspect = input.ViewportAspect, .FramingTargets = input.Targets };
    CameraFramingSelection selection{ .CandidateCount = input.NominalViews.GetSize() };
    usize best = 0;
    for (usize index = 0; index < selection.CandidateCount; ++index)
    {
        CameraFramingCandidate& candidate = selection.Candidates[index];
        FrameView(input.NominalViews[index], input.Framing, frame, candidate.Sample, candidate.Framing);
        candidate.IsOrderMet =
            IsOrderMet(input.Order, index == input.Incumbent ? input.OrderTolerance : 0, candidate.Sample, frame);
        if (input.VisibilityTargets.IsEmpty() == false)
        {
            candidate.Visibility = MeasureVisibility(candidate.Sample.Pose,
                                                     input.VisibilityTargets,
                                                     *input.QueriesOrNull,
                                                     MAX_CAMERA_VISIBILITY_CASTS_PER_EYE);
        }
        candidate.Outcome = GetOutcome(candidate, input.MinimumVisibleWeight);
        // Outcomes are declared from the least to the most important lost requirement.
        if (candidate.Outcome < selection.Candidates[best].Outcome)
        {
            best = index;
        }
    }
    const bool hasIncumbent = input.Incumbent != NO_CAMERA_FRAMING_CANDIDATE;
    const bool shouldKeepIncumbent =
        hasIncumbent == true && (selection.Candidates[input.Incumbent].Outcome == CameraFramingOutcome::Accepted ||
                                 selection.Candidates[best].Outcome != CameraFramingOutcome::Accepted);
    selection.Index = shouldKeepIncumbent == true ? input.Incumbent : best;
    selection.HasSwitched = hasIncumbent == true && selection.Index != input.Incumbent;
    outSelection = selection;
    return CameraStatus::Success;
}
} // namespace ludus::gameplay::camera
