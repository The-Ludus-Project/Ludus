// C2 camera collision: near-plane guard, boom and movement sweeps, endpoint validation and bounded recovery.
//
// Thanks to Jonathan Stone, "Third Person Camera Navigation", Game Programming Gems 4, section 4.1 (printed
// pages 303-314). Adopted: compressing the target-to-camera boom separately from collision along the camera's own
// movement, a camera volume that protects the near plane rather than the eye point, and keeping physical
// collision apart from target occlusion. Departures: the eye-centered guard formula, a fixed query bound, explicit
// starting-overlap/unavailable outcomes and transactional failure are Ludus additions; the chapter's Euler spring
// integration and single-ray inside/outside classification are not used. Design review:
// docs/architecture/camera-systems-gems-review.md#third-person-camera-navigation.

#include <ludus/gameplay/camera/collision.hpp>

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
/// Squared-norm tolerance of a unit orientation, matching ValidateCameraSample.
constexpr float32 UNIT_ORIENTATION_TOLERANCE = 1.0e-4F;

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
        if (mQueries->TrySweepSphere(sweep, result) != CameraQueryStatus::Success || isValid(result) == false)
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
    /// A malformed adapter answer is treated as unavailable rather than trusted.
    [[nodiscard]] static bool isValid(const CameraSweepResult& result) noexcept
    {
        return math::IsFinite(result.Fraction) == true && result.Fraction >= 0 && result.Fraction <= 1 &&
               (result.Outcome == CameraSweepOutcome::Clear || result.Outcome == CameraSweepOutcome::Hit ||
                result.Outcome == CameraSweepOutcome::StartedOverlapping);
    }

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
};

[[nodiscard]] bool IsUnitOrientation(const math::Quaternion& orientation) noexcept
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
    CandidatePlacement placement;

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
            placement.IsBoomCompressed = true;
            placement.BlockerId = boom.BlockerId;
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
    placement.SafeBoomScale = fullLength > MIN_SWEEP_LENGTH ? safeLength / fullLength : 1.0;
    placement.BoomScale = boomScale;
    const math::Vector3d proposed = anchor + candidate.OffsetWorld * boomScale;
    math::Vector3d eye = proposed;

    // 3. Movement: the eye must travel from the last safe eye without crossing a blocker.
    if (state.IsPrimed == true)
    {
        const math::Vector3d movement = proposed - state.SafeEyeWorld;
        const float64 movementLength = math::Length(movement);
        if (movementLength > MIN_SWEEP_LENGTH)
        {
            CameraSweepResult travel;
            const CameraStatus status = inoutQueries.TrySweep(
                { .StartWorld = state.SafeEyeWorld, .TranslationWorld = movement, .Radius = guardRadius },
                travel);
            if (status != CameraStatus::Success)
            {
                return status;
            }
            if (travel.Outcome == CameraSweepOutcome::StartedOverlapping)
            {
                // A moving blocker took the retained eye: it is no longer a valid start, so the boom eye (reached
                // from the anchor by a clear sweep) is taken as a cut.
                placement.IsCut = true;
            }
            else if (travel.Outcome == CameraSweepOutcome::Hit)
            {
                const float64 fraction = math::Max(0.0, travel.Fraction - CAMERA_COLLISION_SKIN / movementLength);
                const math::Vector3d stopped = state.SafeEyeWorld + movement * fraction;
                CameraSweepResult reach;
                const CameraStatus reachStatus = inoutQueries.TrySweep(
                    { .StartWorld = anchor, .TranslationWorld = stopped - anchor, .Radius = guardRadius },
                    reach);
                if (reachStatus != CameraStatus::Success)
                {
                    return reachStatus;
                }
                if (reach.Outcome == CameraSweepOutcome::Clear)
                {
                    eye = stopped;
                    placement.IsMovementBlocked = true;
                    placement.BlockerId = travel.BlockerId;
                }
                else
                {
                    // The stopped eye lost its reach to the anchor (for example behind a pillar while orbiting);
                    // holding it would hide the target, so take the boom eye as a cut.
                    placement.IsCut = true;
                }
            }
        }
    }

    // 4. A straight eye movement stays inside the box when both endpoints are inside.
    const CameraRegionBounds& bounds = parameters.RegionBounds;
    if (bounds.IsEyeAllowed(eye) == false ||
        (state.IsPrimed == true && bounds.IsEyeAllowed(state.SafeEyeWorld) == false))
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
        outOutcome = CandidateOutcome::Rejected;
        return CameraStatus::Success;
    }
    placement.EyeWorld = eye;
    outPlacement = placement;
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
} // namespace

CameraStatus ValidateCameraCollisionParameters(const CameraCollisionParameters& parameters) noexcept
{
    const CameraRegionBounds& bounds = parameters.RegionBounds;
    if (math::IsFinite(parameters.BodyRadius) == false || parameters.BodyRadius <= 0 ||
        IsNonnegative(parameters.GuardMargin) == false || IsNonnegative(parameters.MinimumBoomLength) == false ||
        IsNonnegative(parameters.RecoveryHalfLifeSeconds) == false ||
        IsNonnegative(parameters.RecoveryHysteresis) == false || math::IsFinite(bounds.MinimumWorld) == false ||
        math::IsFinite(bounds.MaximumWorld) == false || bounds.MinimumWorld.X > bounds.MaximumWorld.X ||
        bounds.MinimumWorld.Y > bounds.MaximumWorld.Y || bounds.MinimumWorld.Z > bounds.MaximumWorld.Z)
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
        if (outcome == CandidateOutcome::Accepted)
        {
            isAccepted = true;
            result.Pose.Position = placement.EyeWorld;
            result.Candidate = candidates[index].Kind;
            result.SafeBoomScale = placement.SafeBoomScale;
            result.BoomScale = placement.BoomScale;
            result.IsBoomCompressed = placement.IsBoomCompressed;
            result.IsMovementBlocked = placement.IsMovementBlocked;
            result.IsCut = placement.IsCut;
            result.BlockerId = placement.BlockerId;
            state =
            {
                .IsPrimed = true,
                .SafeEyeWorld = placement.EyeWorld,
                .BoomScale = placement.BoomScale,
                .Candidate = candidates[index].Kind,
            };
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
    }
    result.QueryCount = counter.GetCount();
    inoutState = state;
    outResult = result;
    return CameraStatus::Success;
}
} // namespace ludus::gameplay::camera
