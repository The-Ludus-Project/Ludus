// C2 camera collision: near-plane guard, boom and movement sweeps, endpoint validation and bounded recovery.
//
// Thanks to Jonathan Stone, "Third Person Camera Navigation", Game Programming Gems 4, section 4.1 (printed
// pages 303-314). Adopted: compressing the target-to-camera boom separately from collision along the camera's own
// movement, a camera volume that protects the near plane rather than the eye point, and keeping physical
// collision apart from target occlusion. Departures: the eye-centered guard formula, a fixed query bound, explicit
// starting-overlap/unavailable outcomes and transactional failure are Ludus additions; the chapter's Euler spring
// integration and single-ray inside/outside classification are not used. Design review:
// docs/architecture/camera-systems-gems-review.md#third-person-camera-navigation.

#include "internal/visibility.h"

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/dynamics.hpp>
#include <ludus/foundation/math/precision.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::gameplay::camera
{
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::uint64;
using foundation::usize;

namespace
{
/// Booms shorter than this many world units are treated as zero length: only the endpoint overlap is tested.
constexpr float64 MIN_SWEEP_LENGTH = 1.0e-9;
/// Recovery snaps to the safe length once within this many world units, so a clear boom reaches its full length.
constexpr float64 RECOVERY_SNAP_DISTANCE = 1.0e-6;

[[nodiscard]] bool IsNonnegative(float32 value) noexcept
{
    return math::IsFinite(value) == true && value >= 0;
}

[[nodiscard]] math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

/// Counts queries against the fixed bound and maps adapter failures to QueryUnavailable.
class QueryCounter final
{
public:
    explicit QueryCounter(const CameraCollisionQueries& queries) noexcept : mQueries(&queries) {}

    [[nodiscard]] CameraStatus TrySweep(const CameraSphereSweep& sweep, CameraSweepResult& outResult) noexcept
    {
        if (mCount >= MAX_CAMERA_COLLISION_QUERIES)
        {
            return CameraStatus::QueryUnavailable;
        }
        ++mCount;
        CameraSweepResult result;
        if (mQueries->TrySweepSphere(sweep, result) != CameraQueryStatus::Success ||
            IsSweepResultValid(result) == false)
        {
            return CameraStatus::QueryUnavailable;
        }
        outResult = result;
        return CameraStatus::Success;
    }

    [[nodiscard]] CameraStatus TryOverlap(const CameraSphereOverlap& overlap, CameraOverlapResult& outResult) noexcept
    {
        if (mCount >= MAX_CAMERA_COLLISION_QUERIES)
        {
            return CameraStatus::QueryUnavailable;
        }
        ++mCount;
        CameraOverlapResult result;
        if (mQueries->TryOverlapSphere(overlap, result) != CameraQueryStatus::Success)
        {
            return CameraStatus::QueryUnavailable;
        }
        outResult = result;
        return CameraStatus::Success;
    }

    [[nodiscard]] usize GetCount() const noexcept
    {
        return mCount;
    }

private:
    const CameraCollisionQueries* mQueries;
    usize mCount = 0;
};

/// One candidate boom: its kind and its full offset from the anchor.
struct Candidate final
{
    CameraCollisionCandidate Kind = CameraCollisionCandidate::Desired;
    math::Vector3d OffsetWorld{};
};

/// Outcome of trying one candidate.
enum class CandidateOutcome : foundation::uint8
{
    Accepted,
    Rejected,
};

/// Accepted placement of one candidate before it is committed.
struct CandidatePlacement final
{
    math::Vector3d EyeWorld{};
    float64 SafeBoomScale = 1.0;
    float64 BoomScale = 1.0;
    bool IsBoomCompressed = false;
    bool IsMovementBlocked = false;
    bool IsCut = false;
    uint64 BlockerId = 0;
    CameraDetourOutcome Detour = CameraDetourOutcome::NotTried;
};

/// Boom lengths of one candidate, in world units.
struct BoomLengths final
{
    /// Accepted length of the previous update.
    float64 Previous = 0.0;
    /// Freshly queried safe length.
    float64 Safe = 0.0;
    /// Desired (unobstructed) length.
    float64 Full = 0.0;
};

/// Boom length after immediate shortening or damped outward recovery with hysteresis.
[[nodiscard]] CameraStatus TryAdvanceBoomLength(const CameraCollisionParameters& parameters,
                                                const BoomLengths& lengths,
                                                float64 deltaSeconds,
                                                float64& outLength) noexcept
{
    const float64 previousLength = lengths.Previous;
    const float64 safeLength = lengths.Safe;
    const float64 fullLength = lengths.Full;
    if (safeLength <= previousLength)
    {
        // Shortening is never damped or delayed, including while paused.
        outLength = safeLength;
        return CameraStatus::Success;
    }
    const bool isClear = safeLength >= fullLength;
    if (isClear == false && safeLength < previousLength + static_cast<float64>(parameters.RecoveryHysteresis))
    {
        outLength = previousLength;
        return CameraStatus::Success;
    }
    float64 weight = 0;
    if (math::TryComputeExponentialDampingWeight(static_cast<float64>(parameters.RecoveryHalfLifeSeconds),
                                                 deltaSeconds,
                                                 weight) != math::MathStatus::Success)
    {
        return CameraStatus::InvalidInput;
    }
    float64 length = previousLength + (safeLength - previousLength) * weight;
    if (safeLength - length <= RECOVERY_SNAP_DISTANCE)
    {
        length = safeLength;
    }
    outLength = length;
    return CameraStatus::Success;
}

// Thanks to Marc Christie and Patrick Olivier, "Camera Control in Computer Graphics", Eurographics 2006
// STAR, pp. 96-98 (https://doi.org/10.2312/egst.20061054), for distinguishing path planning from viewpoint
// selection. Ludus tests one local waypoint in the current snapshot, without a roadmap or a cached path.
[[nodiscard]] CameraStatus TryProbeDetour(const CameraCollisionInput& input,
                                          const CameraSphereSweep& movement,
                                          float64 movementLength,
                                          QueryCounter& inoutQueries,
                                          math::Vector3d& inoutEyeWorld,
                                          CameraDetourOutcome& outDetour) noexcept
{
    // Step across the shoulder by one guard diameter (at most the original travel) and leave up to one
    // radius of travel for the second leg. A centered shot breaks the tie toward camera right.
    const math::Vector3d right = Widen(math::Rotate(input.Desired.Orientation, {1, 0, 0}));
    const float64 side = math::Dot(inoutEyeWorld - input.AnchorWorld, right) > 0 ? -1.0 : 1.0;
    const float64 lateral = math::Min(2 * movement.Radius, movementLength);
    const float64 remaining = math::Min(0.5, movement.Radius / movementLength);
    const math::Vector3d waypoint = inoutEyeWorld + right * (side * lateral) - movement.TranslationWorld * remaining;

    const CameraRegionBounds& bounds = input.Parameters.RegionBounds;
    if (math::IsFinite(waypoint) == false || bounds.IsEyeAllowed(waypoint) == false ||
        bounds.IsEyeAllowed(inoutEyeWorld) == false ||
        math::Distance(input.AnchorWorld, waypoint) < static_cast<float64>(input.Parameters.MinimumBoomLength))
    {
        outDetour = CameraDetourOutcome::OutsideLimits;
        return CameraStatus::Success;
    }
    struct Probe final
    {
        math::Vector3d StartWorld;
        math::Vector3d EndWorld;
        CameraDetourOutcome Failure;
    };
    const foundation::StaticArray<Probe, CAMERA_DETOUR_QUERIES> probes{{
        {movement.StartWorld, waypoint, CameraDetourOutcome::FirstLegBlocked},
        {waypoint, inoutEyeWorld, CameraDetourOutcome::SecondLegBlocked},
        {input.AnchorWorld, waypoint, CameraDetourOutcome::AnchorPathBlocked},
    }};
    for (const Probe& probe : probes)
    {
        CameraSweepResult result;
        const CameraStatus status = inoutQueries.TrySweep(
            {
                .StartWorld = probe.StartWorld,
                .TranslationWorld = probe.EndWorld - probe.StartWorld,
                .Radius = movement.Radius,
            },
            result);
        if (status != CameraStatus::Success || result.Outcome != CameraSweepOutcome::Clear)
        {
            outDetour = probe.Failure;
            return status;
        }
    }
    inoutEyeWorld = waypoint;
    outDetour = CameraDetourOutcome::Waypoint;
    return CameraStatus::Success;
}

/// Validate this tick's actual displacement. A covered start cannot be the first leg of any continuous path.
[[nodiscard]] CameraStatus TryResolveMovement(const CameraCollisionInput& input,
                                              const CameraSphereSweep& movement,
                                              bool shouldTryDetour,
                                              QueryCounter& inoutQueries,
                                              CandidatePlacement& inoutPlacement) noexcept
{
    const float64 length = math::Length(movement.TranslationWorld);
    if (length <= MIN_SWEEP_LENGTH)
    {
        return CameraStatus::Success;
    }
    CameraSweepResult travel;
    const CameraStatus status = inoutQueries.TrySweep(movement, travel);
    if (status != CameraStatus::Success || travel.Outcome == CameraSweepOutcome::Clear)
    {
        return status;
    }
    if (travel.Outcome == CameraSweepOutcome::StartedOverlapping)
    {
        inoutPlacement.IsCut = true;
        return CameraStatus::Success;
    }

    if (shouldTryDetour == true)
    {
        const CameraStatus detourStatus =
            TryProbeDetour(input, movement, length, inoutQueries, inoutPlacement.EyeWorld, inoutPlacement.Detour);
        if (detourStatus != CameraStatus::Success)
        {
            return detourStatus;
        }
    }
    if (inoutPlacement.Detour != CameraDetourOutcome::Waypoint)
    {
        const float64 fraction = math::Max(0.0, travel.Fraction - CAMERA_COLLISION_SKIN / length);
        const math::Vector3d stopped = movement.StartWorld + movement.TranslationWorld * fraction;
        CameraSweepResult reach;
        const CameraStatus reachStatus = inoutQueries.TrySweep(
            {
                .StartWorld = input.AnchorWorld,
                .TranslationWorld = stopped - input.AnchorWorld,
                .Radius = movement.Radius,
            },
            reach);
        if (reachStatus != CameraStatus::Success)
        {
            return reachStatus;
        }
        if (reach.Outcome != CameraSweepOutcome::Clear)
        {
            // The stop lost its reach to the anchor. The validated boom eye requires a cut.
            inoutPlacement.IsCut = true;
            return CameraStatus::Success;
        }
        inoutPlacement.EyeWorld = stopped;
    }
    inoutPlacement.IsMovementBlocked = true;
    inoutPlacement.BlockerId = travel.BlockerId;
    return CameraStatus::Success;
}

/// Run the four checks of one candidate. Query failures propagate; infeasibility is a Rejected outcome.
[[nodiscard]] CameraStatus TryPlaceCandidate(const CameraCollisionInput& input,
                                             const Candidate& candidate,
                                             const CameraCollisionState& state,
                                             float64 guardRadius,
                                             QueryCounter& inoutQueries,
                                             CandidateOutcome& outOutcome,
                                             bool& inoutIsAnchorObstructed,
                                             CandidatePlacement& outPlacement) noexcept
{
    const CameraCollisionParameters& parameters = input.Parameters;
    const math::Vector3d anchor = input.AnchorWorld;
    const float64 fullLength = math::Length(candidate.OffsetWorld);
    outPlacement = {};

    // 1. Boom: the anchor must start clear, and a hit shortens the boom at once.
    float64 safeLength = fullLength;
    if (fullLength > MIN_SWEEP_LENGTH)
    {
        CameraSweepResult boom;
        const CameraStatus status = inoutQueries.TrySweep(
            { .StartWorld = anchor, .TranslationWorld = candidate.OffsetWorld, .Radius = guardRadius },
            boom);
        if (status != CameraStatus::Success)
        {
            return status;
        }
        if (boom.Outcome == CameraSweepOutcome::StartedOverlapping)
        {
            inoutIsAnchorObstructed = true;
            outOutcome = CandidateOutcome::Rejected;
            return CameraStatus::Success;
        }
        if (boom.Outcome == CameraSweepOutcome::Hit)
        {
            safeLength = math::Max(0.0, boom.Fraction * fullLength - CAMERA_COLLISION_SKIN);
            outPlacement.IsBoomCompressed = true;
            outPlacement.BlockerId = boom.BlockerId;
        }
    }
    const float64 minimumLength = math::Min(static_cast<float64>(parameters.MinimumBoomLength), fullLength);
    if (safeLength < minimumLength)
    {
        outOutcome = CandidateOutcome::Rejected;
        return CameraStatus::Success;
    }

    // 2. Recovery: only the same candidate continues its damped boom; anything else takes the safe length.
    float64 length = safeLength;
    if (state.IsPrimed == true && state.Candidate == candidate.Kind)
    {
        const BoomLengths lengths
        {
            .Previous = state.BoomScale * fullLength,
            .Safe = safeLength,
            .Full = fullLength,
        };
        const CameraStatus status = TryAdvanceBoomLength(parameters, lengths, input.DeltaSeconds, length);
        if (status != CameraStatus::Success)
        {
            return status;
        }
    }
    const float64 boomScale = fullLength > MIN_SWEEP_LENGTH ? length / fullLength : 1.0;
    outPlacement.SafeBoomScale = fullLength > MIN_SWEEP_LENGTH ? safeLength / fullLength : 1.0;
    outPlacement.BoomScale = boomScale;
    outPlacement.EyeWorld = anchor + candidate.OffsetWorld * boomScale;

    const CameraRegionBounds& bounds = parameters.RegionBounds;
    if (state.IsPrimed == true && bounds.IsEyeAllowed(state.SafeEyeWorld) == false)
    {
        outOutcome = CandidateOutcome::Rejected;
        return CameraStatus::Success;
    }

    // 3. Only the desired shot may spend the solve's single detour allowance.
    if (state.IsPrimed == true)
    {
        const CameraSphereSweep movement
        {
            .StartWorld = state.SafeEyeWorld,
            .TranslationWorld = outPlacement.EyeWorld - state.SafeEyeWorld,
            .Radius = guardRadius,
        };
        const bool shouldTryDetour =
            parameters.ShouldTryDetour == true && candidate.Kind == CameraCollisionCandidate::Desired;
        const CameraStatus status = TryResolveMovement(input, movement, shouldTryDetour, inoutQueries, outPlacement);
        if (status != CameraStatus::Success)
        {
            return status;
        }
    }

    const math::Vector3d eye = outPlacement.EyeWorld;
    // 4. A straight eye movement stays inside the box when both endpoints are inside.
    if (bounds.IsEyeAllowed(eye) == false)
    {
        outOutcome = CandidateOutcome::Rejected;
        return CameraStatus::Success;
    }
    CameraOverlapResult endpoint;
    const CameraStatus status = inoutQueries.TryOverlap({ .CenterWorld = eye, .Radius = guardRadius }, endpoint);
    if (status != CameraStatus::Success)
    {
        return status;
    }
    if (endpoint.IsOverlapping == true || math::IsFinite(eye) == false)
    {
        if (outPlacement.Detour == CameraDetourOutcome::Waypoint)
        {
            outPlacement.Detour = CameraDetourOutcome::WaypointOverlapping;
        }
        outOutcome = CandidateOutcome::Rejected;
        return CameraStatus::Success;
    }
    outOutcome = CandidateOutcome::Accepted;
    return CameraStatus::Success;
}

/// Build the candidate list in its fixed order. The alternates exist only for a nonzero shoulder offset.
[[nodiscard]] CameraStatus
TryBuildCandidates(const CameraCollisionInput& input,
                   foundation::StaticArray<Candidate, MAX_CAMERA_COLLISION_CANDIDATES>& outCandidates,
                   usize& outCount) noexcept
{
    const math::Vector3d offset = input.Desired.Position - input.AnchorWorld;
    usize count = 0;
    outCandidates[count] = { .Kind = CameraCollisionCandidate::Desired, .OffsetWorld = offset };
    ++count;
    const CameraCollisionParameters& parameters = input.Parameters;
    if (parameters.ShouldTryAlternateShoulder == true || parameters.ShouldTryCenteredBoom == true)
    {
        math::Vector3 narrowed;
        if (math::TryMakeRelative(input.Desired.Position, input.AnchorWorld, MAX_CAMERA_BOOM_COMPONENT, narrowed) !=
            math::MathStatus::Success)
        {
            return CameraStatus::OutOfRange;
        }
        const math::Quaternion orientation = input.Desired.Orientation;
        const math::Vector3 local = math::Rotate(math::Conjugate(orientation), narrowed);
        if (local.X != 0)
        {
            if (parameters.ShouldTryAlternateShoulder == true)
            {
                outCandidates[count] =
                {
                    .Kind = CameraCollisionCandidate::AlternateShoulder,
                    .OffsetWorld = Widen(math::Rotate(orientation, {-local.X, local.Y, local.Z})),
                };
                ++count;
            }
            if (parameters.ShouldTryCenteredBoom == true)
            {
                outCandidates[count] =
                {
                    .Kind = CameraCollisionCandidate::CenteredBoom,
                    .OffsetWorld = Widen(math::Rotate(orientation, {0, local.Y, local.Z})),
                };
                ++count;
            }
        }
    }
    outCount = count;
    return CameraStatus::Success;
}

/// Publish one accepted placement, keeping the solve-wide fields of the result.
void ApplyPlacement(CameraCollisionCandidate kind,
                    const CandidatePlacement& placement,
                    CameraCollisionState& outState,
                    CameraCollisionResult& inoutResult) noexcept
{
    inoutResult.Pose.Position = placement.EyeWorld;
    inoutResult.Candidate = kind;
    inoutResult.SafeBoomScale = placement.SafeBoomScale;
    inoutResult.BoomScale = placement.BoomScale;
    inoutResult.IsBoomCompressed = placement.IsBoomCompressed;
    inoutResult.IsMovementBlocked = placement.IsMovementBlocked;
    inoutResult.IsCut = placement.IsCut;
    inoutResult.BlockerId = placement.BlockerId;
    outState =
    {
        .IsPrimed = true,
        .SafeEyeWorld = placement.EyeWorld,
        .BoomScale = placement.BoomScale,
        .Candidate = kind,
    };
}

/// Spend part of the visibility allowance on one eye and add the casts to the trace.
[[nodiscard]] CameraVisibilityMeasurement MeasureEye(const CameraCollisionInput& input,
                                                     const CameraCollisionQueries& queries,
                                                     math::Vector3d eyeWorld,
                                                     CameraVisibilityTrace& inoutTrace) noexcept
{
    const usize remaining = static_cast<usize>(input.Parameters.Visibility.MaximumCasts) - inoutTrace.CastCount;
    const CameraVisibilityMeasurement measurement =
        MeasureVisibility({ .Position = eyeWorld, .Orientation = input.Desired.Orientation },
                          input.VisibilityTargets,
                          queries,
                          remaining);
    inoutTrace.CastCount += measurement.CastCount;
    return measurement;
}

/// Record the visible weight of the eye that the solve currently intends to publish.
void ApplyMeasurement(const CameraVisibilityParameters& parameters,
                      const CameraVisibilityMeasurement& measurement,
                      CameraVisibilityTrace& inoutTrace) noexcept
{
    inoutTrace.VisibleWeight = measurement.VisibleWeight;
    inoutTrace.UnknownWeight = measurement.UnknownWeight;
    inoutTrace.IsTargetMet = IsVisibleWeightMet(parameters, measurement.VisibleWeight);
}

/// Candidates the mandatory solve has not tried yet, in trial order.
using RemainingCandidates = foundation::BorrowedView<const Candidate>;

/// Optional stage: measure the accepted base and, while it is below target, score the remaining safe candidates.
/// No outcome here fails the solve. Anything incomplete keeps the base and is reported in the trace.
void SelectVisibleCandidate(const CameraCollisionInput& input,
                            const CameraCollisionQueries& queries,
                            const CameraCollisionState& previous,
                            RemainingCandidates remaining,
                            QueryCounter& inoutQueries,
                            CameraCollisionState& inoutState,
                            CameraCollisionResult& inoutResult) noexcept
{
    const CameraVisibilityParameters& parameters = input.Parameters.Visibility;
    CameraVisibilityTrace& trace = inoutResult.Visibility;
    const CameraVisibilityMeasurement base = MeasureEye(input, queries, inoutResult.Pose.Position, trace);
    trace.Status = base.Status;
    ApplyMeasurement(parameters, base, trace);
    if (base.Status != CameraVisibilityStatus::Complete)
    {
        return;
    }
    trace.Scores[0] =
        ScoreCandidate(input, previous, inoutResult.Candidate, inoutResult.Pose.Position, base.VisibleWeight);
    trace.ScoreCount = 1;
    if (trace.IsTargetMet == true)
    {
        return;
    }
    const bool isBaseCut = inoutResult.IsCut;
    float64 lowestCost = trace.Scores[0].Cost;
    for (const Candidate& candidate : remaining)
    {
        CandidateOutcome outcome = CandidateOutcome::Rejected;
        CandidatePlacement placement;
        if (TryPlaceCandidate(input,
                              candidate,
                              previous,
                              inoutResult.GuardRadius,
                              inoutQueries,
                              outcome,
                              inoutResult.IsAnchorObstructed,
                              placement) != CameraStatus::Success)
        {
            trace.Status = CameraVisibilityStatus::Unavailable;
            return;
        }
        if (outcome == CandidateOutcome::Rejected || (placement.IsCut == true && isBaseCut == false))
        {
            continue;
        }
        const CameraVisibilityMeasurement measurement = MeasureEye(input, queries, placement.EyeWorld, trace);
        if (measurement.Status != CameraVisibilityStatus::Complete)
        {
            trace.Status = measurement.Status;
            return;
        }
        const CameraCandidateScore score =
            ScoreCandidate(input, previous, candidate.Kind, placement.EyeWorld, measurement.VisibleWeight);
        trace.Scores[trace.ScoreCount] = score;
        ++trace.ScoreCount;
        if (score.Cost < lowestCost)
        {
            lowestCost = score.Cost;
            if (inoutResult.Detour == CameraDetourOutcome::Waypoint)
            {
                // The base's waypoint is not what this update publishes.
                inoutResult.Detour = CameraDetourOutcome::NotTried;
            }
            ApplyPlacement(candidate.Kind, placement, inoutState, inoutResult);
            ApplyMeasurement(parameters, measurement, trace);
        }
    }
}
} // namespace

CameraStatus ValidateCameraCollisionParameters(const CameraCollisionParameters& parameters) noexcept
{
    const CameraRegionBounds& bounds = parameters.RegionBounds;
    if (math::IsFinite(parameters.BodyRadius) == false || parameters.BodyRadius <= 0 ||
        IsNonnegative(parameters.GuardMargin) == false || IsNonnegative(parameters.MinimumBoomLength) == false ||
        IsNonnegative(parameters.RecoveryHalfLifeSeconds) == false ||
        IsNonnegative(parameters.RecoveryHysteresis) == false || math::IsFinite(bounds.MinimumWorld) == false ||
        math::IsFinite(bounds.MaximumWorld) == false || bounds.MinimumWorld.X > bounds.MaximumWorld.X ||
        bounds.MinimumWorld.Y > bounds.MaximumWorld.Y || bounds.MinimumWorld.Z > bounds.MaximumWorld.Z ||
        AreVisibilityParametersValid(parameters.Visibility) == false)
    {
        return CameraStatus::InvalidInput;
    }
    return CameraStatus::Success;
}

CameraStatus TryComputeCameraGuardRadius(const CameraLens& lens,
                                         float32 viewportAspect,
                                         const CameraCollisionParameters& parameters,
                                         float64& outRadius) noexcept
{
    const CameraSample probe{ .Lens = lens };
    if (ValidateCameraSample(probe) != CameraStatus::Success || math::IsFinite(viewportAspect) == false ||
        viewportAspect <= 0 || ValidateCameraCollisionParameters(parameters) != CameraStatus::Success)
    {
        return CameraStatus::InvalidInput;
    }
    const float64 aspect = static_cast<float64>(viewportAspect);
    const float64 nearDistance = static_cast<float64>(lens.NearPlane);
    float64 halfHeight = 0;
    if (lens.Projection == CameraProjection::OrthographicFinite)
    {
        const float64 span =
            math::Max(static_cast<float64>(lens.VerticalSpan), static_cast<float64>(lens.MinimumVisibleWidth) / aspect);
        halfHeight = 0.5 * span;
    }
    else
    {
        const float64 halfFov = 0.5 * static_cast<float64>(lens.VerticalFov);
        halfHeight = nearDistance * math::Sin(halfFov) / math::Cos(halfFov);
    }
    const float64 halfWidth = aspect * halfHeight;
    const float64 enclosing =
        math::Sqrt(nearDistance * nearDistance + halfHeight * halfHeight + halfWidth * halfWidth) +
        static_cast<float64>(parameters.GuardMargin);
    const float64 radius = math::Max(enclosing, static_cast<float64>(parameters.BodyRadius));
    if (math::IsFinite(radius) == false || radius > MAX_CAMERA_BOOM_COMPONENT)
    {
        return CameraStatus::OutOfRange;
    }
    outRadius = radius;
    return CameraStatus::Success;
}

CameraStatus TrySolveCameraCollision(const CameraCollisionInput& input,
                                     const CameraCollisionQueries& queries,
                                     CameraCollisionState& inoutState,
                                     CameraCollisionResult& outResult) noexcept
{
    if (input.Parameters.IsEnabled == false || math::IsFinite(input.AnchorWorld) == false ||
        math::IsFinite(input.Desired.Position) == false || IsUnitOrientation(input.Desired.Orientation) == false ||
        math::IsFinite(input.DeltaSeconds) == false || input.DeltaSeconds < 0 ||
        (inoutState.IsPrimed == true &&
         (math::IsFinite(inoutState.SafeEyeWorld) == false || math::IsFinite(inoutState.BoomScale) == false ||
          inoutState.BoomScale < 0 || inoutState.BoomScale > 1)))
    {
        return CameraStatus::InvalidInput;
    }
    float64 guardRadius = 0;
    const CameraStatus guardStatus =
        TryComputeCameraGuardRadius(input.Lens, input.ViewportAspect, input.Parameters, guardRadius);
    if (guardStatus != CameraStatus::Success)
    {
        return guardStatus;
    }
    const bool isVisibilityEnabled = input.Parameters.Visibility.IsEnabled;
    if (isVisibilityEnabled == true)
    {
        const CameraStatus targetStatus = ValidateVisibilityTargets(input.VisibilityTargets);
        if (targetStatus != CameraStatus::Success)
        {
            return targetStatus;
        }
    }
    foundation::StaticArray<Candidate, MAX_CAMERA_COLLISION_CANDIDATES> candidates{};
    usize candidateCount = 0;
    const CameraStatus buildStatus = TryBuildCandidates(input, candidates, candidateCount);
    if (buildStatus != CameraStatus::Success)
    {
        return buildStatus;
    }

    QueryCounter counter(queries);
    CameraCollisionResult result
    {
        .Pose = input.Desired,
        .DesiredEyeWorld = input.Desired.Position,
        .GuardRadius = guardRadius,
        .SceneRevision = queries.GetSceneRevision(),
    };
    const bool shouldMeasure = isVisibilityEnabled == true && input.VisibilityTargets.IsEmpty() == false;
    if (isVisibilityEnabled == true && shouldMeasure == false)
    {
        result.Visibility.Status = CameraVisibilityStatus::NoTargets;
    }
    CameraCollisionState state = inoutState;
    bool isAccepted = false;
    for (usize index = 0; index < candidateCount && isAccepted == false; ++index)
    {
        CandidateOutcome outcome = CandidateOutcome::Rejected;
        CandidatePlacement placement;
        const CameraStatus status = TryPlaceCandidate(input,
                                                      candidates[index],
                                                      inoutState,
                                                      guardRadius,
                                                      counter,
                                                      outcome,
                                                      result.IsAnchorObstructed,
                                                      placement);
        if (status != CameraStatus::Success)
        {
            return status;
        }
        if (placement.Detour != CameraDetourOutcome::NotTried)
        {
            result.Detour = placement.Detour;
        }
        if (outcome == CandidateOutcome::Accepted)
        {
            isAccepted = true;
            ApplyPlacement(candidates[index].Kind, placement, state, result);
            if (shouldMeasure == true)
            {
                const usize firstRemaining = index + 1;
                const RemainingCandidates remaining(candidates.GetData() + firstRemaining,
                                                    candidateCount - firstRemaining);
                SelectVisibleCandidate(input, queries, inoutState, remaining, counter, state, result);
            }
        }
    }
    if (isAccepted == false)
    {
        // Holding requires the old eye to pass both the current region and the scene checks.
        if (inoutState.IsPrimed == false ||
            input.Parameters.RegionBounds.IsEyeAllowed(inoutState.SafeEyeWorld) == false)
        {
            return CameraStatus::NoValidPose;
        }
        CameraOverlapResult held;
        const CameraStatus status =
            counter.TryOverlap({ .CenterWorld = inoutState.SafeEyeWorld, .Radius = guardRadius }, held);
        if (status != CameraStatus::Success)
        {
            return status;
        }
        if (held.IsOverlapping == true)
        {
            return CameraStatus::NoValidPose;
        }
        result.Pose.Position = inoutState.SafeEyeWorld;
        result.Candidate = CameraCollisionCandidate::HeldPose;
        result.SafeBoomScale = 0;
        result.BoomScale = 0;
        state.Candidate = CameraCollisionCandidate::HeldPose;
        if (shouldMeasure == true)
        {
            const CameraVisibilityMeasurement measurement =
                MeasureEye(input, queries, result.Pose.Position, result.Visibility);
            result.Visibility.Status = measurement.Status;
            ApplyMeasurement(input.Parameters.Visibility, measurement, result.Visibility);
        }
    }
    result.QueryCount = counter.GetCount();
    inoutState = state;
    outResult = result;
    return CameraStatus::Success;
}
} // namespace ludus::gameplay::camera
