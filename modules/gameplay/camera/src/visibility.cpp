// Optional target visibility for C2 recovery: weighted region probes and separate candidate scores.
//
// Thanks to Marc Christie and Patrick Olivier, "Camera Control in Computer Graphics: Models, Techniques and
// Applications", SIGGRAPH Asia 2009 course, Part V, slides 107-110,
// https://history.siggraph.org/wp-content/uploads/2025/07/2009-SA_Courses_Christie_Camera-Control-in-Computer-Graphics.pdf.
// Adopted: casting to several points of the target's approximate surface, because a single point does not
// characterize partial visibility, and repeating that test for several candidate viewpoints.
// Departures: the fixed four-sample disc pattern, authored region weights, the separate cast allowance with unknown
// weight and the rule that visibility never overrides clearance are Ludus choices. Measurements:
// docs/architecture/camera-systems-gems-review.md#c2-target-visibility-probes.

#include "internal/visibility.h"
#include "internal/composition.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::gameplay::camera
{
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::usize;

namespace
{
/// Squared length below which a direction cannot orient the sample disc.
constexpr float64 MIN_DIRECTION_SQUARED = 1.0e-12;
/// Slack for float32 region weights whose normalized sum rounds just below an equal authored target.
constexpr float64 VISIBLE_WEIGHT_TOLERANCE = 1.0e-6;
/// Squared-norm tolerance of a unit orientation, matching ValidateCameraSample.
constexpr float32 UNIT_ORIENTATION_TOLERANCE = 1.0e-4F;
/// Distance of a disc quadrant's area centroid from the center, in disc radii: 4 * sqrt(2) / (3 * pi).
constexpr float64 QUADRANT_CENTROID = 0.600210877;
/// Centroid offsets of the first quadrant along its own axes, turned 22.5 degrees from the image axes. The other
/// three are quarter turns, so the four samples have four distinct heights and four distinct horizontal offsets.
constexpr float64 WIDE_OFFSET = QUADRANT_CENTROID * 0.9238795325;   // ludus-style: magic-number cosine of 22.5 degrees
constexpr float64 NARROW_OFFSET = QUADRANT_CENTROID * 0.3826834324; // ludus-style: magic-number sine of 22.5 degrees

struct SampleOffset final
{
    float64 Right;
    float64 Up;
};

constexpr foundation::StaticArray<SampleOffset, CAMERA_VISIBILITY_SAMPLES_PER_TARGET> SAMPLE_OFFSETS{{
    {WIDE_OFFSET, NARROW_OFFSET},
    {-NARROW_OFFSET, WIDE_OFFSET},
    {-WIDE_OFFSET, -NARROW_OFFSET},
    {NARROW_OFFSET, -WIDE_OFFSET},
}};

/// Unit axes spanning the disc that faces the eye.
struct DiscAxes final
{
    math::Vector3d RightWorld;
    math::Vector3d UpWorld;
};

[[nodiscard]] math::Vector3d RotateAxis(math::Quaternion orientation, math::Vector3 axisCamera) noexcept
{
    const math::Vector3 axisWorld = math::Rotate(orientation, axisCamera);
    return {static_cast<float64>(axisWorld.X), static_cast<float64>(axisWorld.Y), static_cast<float64>(axisWorld.Z)};
}

[[nodiscard]] DiscAxes GetFacingAxes(math::Quaternion orientation, math::Vector3d toCenterWorld) noexcept
{
    const math::Vector3d cameraRight = RotateAxis(orientation, {1, 0, 0});
    const math::Vector3d cameraUp = RotateAxis(orientation, {0, 1, 0});
    const float64 distance = math::Length(toCenterWorld);
    if (distance * distance <= MIN_DIRECTION_SQUARED)
    {
        return { .RightWorld = cameraRight, .UpWorld = cameraUp };
    }
    const math::Vector3d forward = toCenterWorld * (1.0 / distance);
    math::Vector3d right = cameraRight - forward * math::Dot(cameraRight, forward);
    if (math::LengthSquared(right) <= MIN_DIRECTION_SQUARED)
    {
        // The region lies exactly along camera right, so camera up is perpendicular to the view line.
        right = cameraUp - forward * math::Dot(cameraUp, forward);
    }
    right = right * (1.0 / math::Length(right));
    return { .RightWorld = right, .UpWorld = math::Cross(right, forward) };
}

[[nodiscard]] bool IsCostValid(float32 cost) noexcept
{
    return math::IsFinite(cost) == true && cost >= 0;
}

[[nodiscard]] float64 GetTotalWeight(foundation::BorrowedView<const CameraVisibilityTarget> targets) noexcept
{
    float64 total = 0;
    for (const CameraVisibilityTarget& target : targets)
    {
        total += static_cast<float64>(target.Weight);
    }
    return total;
}

[[nodiscard]] float64 ComputeCompositionError(const CameraCollisionInput& input, math::Vector3d eyeWorld) noexcept
{
    const float64 inverseTotal = 1.0 / GetTotalWeight(input.VisibilityTargets);
    math::Vector3d centerWorld{};
    for (const CameraVisibilityTarget& target : input.VisibilityTargets)
    {
        centerWorld = centerWorld + target.CenterWorld * (static_cast<float64>(target.Weight) * inverseTotal);
    }
    CameraPose pose = input.Desired;
    CameraImagePoint desired;
    CameraImagePoint actual;
    if (TryProjectCameraPoint(pose, input.Lens, input.ViewportAspect, centerWorld, desired) == false)
    {
        return 1;
    }
    pose.Position = eyeWorld;
    if (TryProjectCameraPoint(pose, input.Lens, input.ViewportAspect, centerWorld, actual) == false)
    {
        return 1;
    }
    return math::Min(1.0, math::Length(math::Vector3d{actual.X - desired.X, actual.Y - desired.Y, 0}));
}
} // namespace

bool IsSweepResultValid(const CameraSweepResult& result) noexcept
{
    return math::IsFinite(result.Fraction) == true && result.Fraction >= 0 && result.Fraction <= 1 &&
           (result.Outcome == CameraSweepOutcome::Clear || result.Outcome == CameraSweepOutcome::Hit ||
            result.Outcome == CameraSweepOutcome::StartedOverlapping);
}

bool IsUnitOrientation(const math::Quaternion& orientation) noexcept
{
    if (math::IsFinite(orientation.X) == false || math::IsFinite(orientation.Y) == false ||
        math::IsFinite(orientation.Z) == false || math::IsFinite(orientation.W) == false)
    {
        return false;
    }
    const float32 norm = orientation.X * orientation.X + orientation.Y * orientation.Y + orientation.Z * orientation.Z +
                         orientation.W * orientation.W;
    return math::Abs(norm - 1.0F) <= UNIT_ORIENTATION_TOLERANCE;
}

bool AreVisibilityParametersValid(const CameraVisibilityParameters& parameters) noexcept
{
    const CameraVisibilityCosts& costs = parameters.Costs;
    return math::IsFinite(parameters.TargetVisibleWeight) == true && parameters.TargetVisibleWeight > 0 &&
           parameters.TargetVisibleWeight <= 1 && parameters.MaximumCasts <= MAX_CAMERA_VISIBILITY_CASTS &&
           IsCostValid(costs.Visibility) == true && IsCostValid(costs.Composition) == true &&
           IsCostValid(costs.ControlDeviation) == true && IsCostValid(costs.Travel) == true;
}

CameraStatus ValidateVisibilityTargets(foundation::BorrowedView<const CameraVisibilityTarget> targets) noexcept
{
    if (targets.GetSize() > MAX_CAMERA_VISIBILITY_TARGETS)
    {
        return CameraStatus::CapacityExceeded;
    }
    if (targets.IsValid() == false)
    {
        return CameraStatus::InvalidInput;
    }
    for (const CameraVisibilityTarget& target : targets)
    {
        if (math::IsFinite(target.CenterWorld) == false || math::IsFinite(target.Radius) == false ||
            target.Radius < 0 || math::IsFinite(target.Weight) == false || target.Weight <= 0)
        {
            return CameraStatus::InvalidInput;
        }
    }
    return CameraStatus::Success;
}

bool IsVisibleWeightMet(const CameraVisibilityParameters& parameters, float64 visibleWeight) noexcept
{
    return visibleWeight + VISIBLE_WEIGHT_TOLERANCE >= static_cast<float64>(parameters.TargetVisibleWeight);
}

CameraVisibilityMeasurement MeasureVisibility(const CameraPose& eyePose,
                                              foundation::BorrowedView<const CameraVisibilityTarget> targets,
                                              const CameraCollisionQueries& queries,
                                              usize maximumCasts) noexcept
{
    CameraVisibilityMeasurement result{ .Status = CameraVisibilityStatus::Complete };
    const float64 totalWeight = GetTotalWeight(targets);
    float64 visible = 0;
    float64 unknown = 0;
    for (const CameraVisibilityTarget& target : targets)
    {
        const bool isPoint = target.Radius == 0;
        const usize sampleCount = isPoint == true ? 1 : SAMPLE_OFFSETS.GetSize();
        const math::Vector3d toCenter = target.CenterWorld - eyePose.Position;
        const DiscAxes axes = GetFacingAxes(eyePose.Orientation, toCenter);
        const float64 radius = static_cast<float64>(target.Radius);
        usize visibleCount = 0;
        usize unknownCount = 0;
        for (usize index = 0; index < sampleCount; ++index)
        {
            if (result.Status == CameraVisibilityStatus::Complete && result.CastCount >= maximumCasts)
            {
                result.Status = CameraVisibilityStatus::Exhausted;
            }
            if (result.Status != CameraVisibilityStatus::Complete)
            {
                ++unknownCount;
                continue;
            }
            // A point region ignores the pattern because its radius is zero.
            const math::Vector3d offset = axes.RightWorld * (SAMPLE_OFFSETS[index].Right * radius) +
                                          axes.UpWorld * (SAMPLE_OFFSETS[index].Up * radius);
            ++result.CastCount;
            CameraSweepResult sweep;
            const CameraQueryStatus status = queries.TrySweepSphere(
                {
                    .StartWorld = eyePose.Position,
                    .TranslationWorld = toCenter + offset,
                    .Radius = CAMERA_VISIBILITY_CAST_RADIUS,
                },
                sweep);
            if (status != CameraQueryStatus::Success || IsSweepResultValid(sweep) == false)
            {
                result.Status = CameraVisibilityStatus::Unavailable;
                ++unknownCount;
                continue;
            }
            if (sweep.Outcome == CameraSweepOutcome::Clear)
            {
                ++visibleCount;
            }
        }
        const float64 weight = static_cast<float64>(target.Weight);
        const float64 inverseSampleCount = 1.0 / static_cast<float64>(sampleCount);
        visible += weight * (static_cast<float64>(visibleCount) * inverseSampleCount);
        unknown += weight * (static_cast<float64>(unknownCount) * inverseSampleCount);
    }
    result.VisibleWeight = visible / totalWeight;
    result.UnknownWeight = unknown / totalWeight;
    return result;
}

CameraCandidateScore ScoreCandidate(const CameraCollisionInput& input,
                                    const CameraCollisionState& previous,
                                    CameraCollisionCandidate candidate,
                                    math::Vector3d eyeWorld,
                                    float64 visibleWeight) noexcept
{
    CameraCandidateScore score{ .Candidate = candidate, .VisibleWeight = visibleWeight };
    score.CompositionError = ComputeCompositionError(input, eyeWorld);
    const float64 boomLength = math::Distance(input.Desired.Position, input.AnchorWorld);
    if (boomLength * boomLength > MIN_DIRECTION_SQUARED)
    {
        score.ControlDeviation = math::Distance(eyeWorld, input.Desired.Position) / boomLength;
        score.Travel = previous.IsPrimed == true ? math::Distance(eyeWorld, previous.SafeEyeWorld) / boomLength : 0;
    }
    const CameraVisibilityParameters& parameters = input.Parameters.Visibility;
    const CameraVisibilityCosts& costs = parameters.Costs;
    const float64 shortfall = IsVisibleWeightMet(parameters, visibleWeight) == true
                                  ? 0
                                  : static_cast<float64>(parameters.TargetVisibleWeight) - visibleWeight;
    score.Cost = static_cast<float64>(costs.Visibility) * shortfall +
                 static_cast<float64>(costs.Composition) * score.CompositionError +
                 static_cast<float64>(costs.ControlDeviation) * score.ControlDeviation +
                 static_cast<float64>(costs.Travel) * score.Travel;
    return score;
}

CameraStatus TryMeasureCameraVisibility(const CameraPose& eyePose,
                                        foundation::BorrowedView<const CameraVisibilityTarget> targets,
                                        const CameraCollisionQueries& queries,
                                        usize maximumCasts,
                                        CameraVisibilityMeasurement& outMeasurement) noexcept
{
    if (math::IsFinite(eyePose.Position) == false || IsUnitOrientation(eyePose.Orientation) == false)
    {
        return CameraStatus::InvalidInput;
    }
    const CameraStatus status = ValidateVisibilityTargets(targets);
    if (status != CameraStatus::Success)
    {
        return status;
    }
    if (targets.IsEmpty() == true)
    {
        outMeasurement = { .Status = CameraVisibilityStatus::NoTargets };
        return CameraStatus::Success;
    }
    outMeasurement = MeasureVisibility(eyePose, targets, queries, maximumCasts);
    return CameraStatus::Success;
}
} // namespace ludus::gameplay::camera
