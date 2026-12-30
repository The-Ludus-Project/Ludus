#include <ludus/gameplay/camera/director.hpp>

#include "internal/composition.h"

#include <ludus/foundation/math/precision.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <limits>

namespace ludus::gameplay::camera
{
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::uint16;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;

namespace
{
/// Largest eye-to-pivot component, in world units, that an AroundPivot blend narrows to a local offset.
constexpr float64 MAX_PIVOT_BLEND_OFFSET = 1.0e6;
/// Horizontal length of a unit view axis below which KeepHorizon treats the view as vertical (about 0.006 degrees).
constexpr float64 VERTICAL_VIEW_HORIZONTAL_LIMIT = 1.0e-4;

[[nodiscard]] CameraStatus ValidateTransition(const CameraTransition& transition) noexcept
{
    if (math::IsFinite(transition.DurationSeconds) == false || transition.DurationSeconds < 0 ||
        (transition.Easing != CameraEasing::Linear && transition.Easing != CameraEasing::SmoothStep) ||
        (transition.Path != CameraBlendPath::Linear && transition.Path != CameraBlendPath::AroundPivot) ||
        (transition.Orientation != CameraBlendOrientation::ShortestArc &&
         transition.Orientation != CameraBlendOrientation::KeepHorizon))
    {
        return CameraStatus::InvalidInput;
    }
    return CameraStatus::Success;
}

[[nodiscard]] CameraStatus ValidateRequest(const CameraRigRequest& request) noexcept
{
    if (ValidateCameraRigDefinition(request.Definition) != CameraStatus::Success ||
        ValidateTransition(request.Transition) != CameraStatus::Success ||
        (request.Definition.Recipe != CameraRecipe::Fixed && request.BindingId == 0))
    {
        return CameraStatus::InvalidInput;
    }
    return CameraStatus::Success;
}

/// First target with the binding, or null for binding zero or an absent target.
[[nodiscard]] const CameraTargetSample* FindTarget(foundation::BorrowedView<const CameraTargetSample> targets,
                                                   uint64 bindingId) noexcept
{
    if (bindingId == 0)
    {
        return nullptr;
    }
    for (const CameraTargetSample& target : targets)
    {
        if (target.BindingId == bindingId)
        {
            return &target;
        }
    }
    return nullptr;
}

/// Same projection kind and clip planes: only magnification may blend.
[[nodiscard]] bool AreLensesCompatible(const CameraLens& first, const CameraLens& second) noexcept
{
    return first.Projection == second.Projection && first.NearPlane == second.NearPlane &&
           (first.Projection == CameraProjection::PerspectiveInfinite || first.FarPlane == second.FarPlane);
}

[[nodiscard]] float64 Ease(CameraEasing easing, float64 time) noexcept
{
    return easing == CameraEasing::SmoothStep ? math::SmoothStep01(time) : time;
}

[[nodiscard]] math::Vector3d LerpPosition(math::Vector3d first, math::Vector3d second, float64 weight) noexcept
{
    return {math::Lerp(first.X, second.X, weight),
            math::Lerp(first.Y, second.Y, weight),
            math::Lerp(first.Z, second.Z, weight)};
}

[[nodiscard]] math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

/// Perspective magnification cot(verticalFov / 2).
[[nodiscard]] float64 GetPerspectiveScale(float32 verticalFov) noexcept
{
    const float64 half = 0.5 * static_cast<float64>(verticalFov);
    return math::Cos(half) / math::Sin(half);
}

/// Interpolate magnification geometrically (linear in log projection scale); clip planes are shared.
[[nodiscard]] CameraStatus
TryBlendLens(const CameraLens& from, const CameraLens& to, float64 weight, CameraLens& outLens) noexcept
{
    CameraLens lens = to;
    if (to.Projection == CameraProjection::OrthographicFinite)
    {
        const float64 logSpan = math::Lerp(math::Log(static_cast<float64>(from.VerticalSpan)),
                                           math::Log(static_cast<float64>(to.VerticalSpan)),
                                           weight);
        lens.VerticalSpan = static_cast<float32>(math::Exp(logSpan));
        lens.MinimumVisibleWidth =
            math::Lerp(from.MinimumVisibleWidth, to.MinimumVisibleWidth, static_cast<float32>(weight));
    }
    else
    {
        const float64 logScale = math::Lerp(math::Log(GetPerspectiveScale(from.VerticalFov)),
                                            math::Log(GetPerspectiveScale(to.VerticalFov)),
                                            weight);
        lens.VerticalFov = static_cast<float32>(2.0 * math::Atan2(1.0, math::Exp(logScale)));
    }
    if (math::IsFinite(lens.VerticalSpan) == false || math::IsFinite(lens.VerticalFov) == false)
    {
        return CameraStatus::OutOfRange;
    }
    outLens = lens;
    return CameraStatus::Success;
}

/// Heading about world +Y, pitch about the yawed +X and roll about the view axis: q = Ry(yaw) Rx(pitch) Rz(roll).
struct HorizonAngles final
{
    float64 Yaw = 0;
    float64 Pitch = 0;
    float64 Roll = 0;
};

[[nodiscard]] HorizonAngles GetHorizonAngles(math::Quaternion orientation) noexcept
{
    const math::Vector3d rightWorld = Widen(math::Rotate(orientation, {1, 0, 0}));
    const math::Vector3d upWorld = Widen(math::Rotate(orientation, {0, 1, 0}));
    const math::Vector3d backWorld = Widen(math::Rotate(orientation, {0, 0, 1}));
    const float64 horizontal = math::Sqrt(backWorld.X * backWorld.X + backWorld.Z * backWorld.Z);
    const float64 pitch = math::Atan2(-backWorld.Y, horizontal);
    if (horizontal < VERTICAL_VIEW_HORIZONTAL_LIMIT)
    {
        // Straight up or down, heading and roll turn about the same axis: fold the roll into the heading.
        return { .Yaw = math::Atan2(-rightWorld.Z, rightWorld.X), .Pitch = pitch };
    }
    return
    {
        .Yaw = math::Atan2(backWorld.X, backWorld.Z),
        .Pitch = pitch,
        .Roll = math::Atan2(rightWorld.Y, upWorld.Y),
    };
}

/// Signed turn from `from` to `to` in [-pi, pi); exactly half a turn maps to -pi.
[[nodiscard]] float64 GetShortestTurn(float64 from, float64 to) noexcept
{
    const float64 turn = to - from;
    return turn - (math::kTau * math::Floor((turn + math::kPi) / math::kTau));
}

// Thanks to Phil Wilkins, "Iterating on a Dynamic Camera System", GDC 2011, slides 14 and 17-35: blending camera
// orientation as heading, pitch and roll, rather than as a quaternion, keeps a blend between two level cameras
// from rolling. Ludus interpolates the heading angle by its shortest turn instead of the talk's 2D heading vector
// and folds roll into heading for vertical views instead of adding a gimbal-lock transform. Reading details:
// docs/architecture/camera-systems-gems-review.md#iterating-on-a-dynamic-camera-system.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): ordered from/to endpoints, as in math::SlerpShortest.
[[nodiscard]] CameraStatus TryBlendHorizonOrientation(math::Quaternion from,
                                                      math::Quaternion to,
                                                      float64 weight,
                                                      math::Quaternion& outOrientation) noexcept
{
    const HorizonAngles first = GetHorizonAngles(from);
    const HorizonAngles second = GetHorizonAngles(to);
    const float64 yaw = first.Yaw + GetShortestTurn(first.Yaw, second.Yaw) * weight;
    const float64 pitch = math::Lerp(first.Pitch, second.Pitch, weight);
    const float64 roll = first.Roll + GetShortestTurn(first.Roll, second.Roll) * weight;
    math::Quaternion yawRotation;
    math::Quaternion pitchRotation;
    math::Quaternion rollRotation;
    math::Quaternion orientation;
    if (math::TryFromAxisAngle({0, 1, 0}, static_cast<float32>(yaw), yawRotation) != math::MathStatus::Success ||
        math::TryFromAxisAngle({1, 0, 0}, static_cast<float32>(pitch), pitchRotation) != math::MathStatus::Success ||
        math::TryFromAxisAngle({0, 0, 1}, static_cast<float32>(roll), rollRotation) != math::MathStatus::Success ||
        math::TryNormalize(yawRotation * pitchRotation * rollRotation, orientation) != math::MathStatus::Success)
    {
        return CameraStatus::OutOfRange;
    }
    outOrientation = orientation;
    return CameraStatus::Success;
}

/// Blend two published endpoints along the transition path.
[[nodiscard]] CameraStatus TryBlendPose(const CameraPose& fromPose,
                                        const math::Vector3d& fromPivot,
                                        const CameraPose& toPose,
                                        const math::Vector3d& toPivot,
                                        float64 weight,
                                        const CameraTransition& transition,
                                        CameraPose& outPose,
                                        math::Vector3d& outPivot) noexcept
{
    math::Quaternion orientation =
        math::SlerpShortest(fromPose.Orientation, toPose.Orientation, static_cast<float32>(weight));
    if (transition.Orientation == CameraBlendOrientation::KeepHorizon &&
        TryBlendHorizonOrientation(fromPose.Orientation, toPose.Orientation, weight, orientation) !=
            CameraStatus::Success)
    {
        return CameraStatus::OutOfRange;
    }
    const math::Vector3d pivot = LerpPosition(fromPivot, toPivot, weight);
    math::Vector3d eye = LerpPosition(fromPose.Position, toPose.Position, weight);
    if (transition.Path == CameraBlendPath::AroundPivot)
    {
        // Each endpoint's eye, expressed in its own camera frame relative to its pivot, keeps the shared pivot on
        // the same image location while the orientation turns.
        math::Vector3 fromOffset;
        math::Vector3 toOffset;
        if (math::TryMakeRelative(fromPose.Position, fromPivot, MAX_PIVOT_BLEND_OFFSET, fromOffset) !=
                math::MathStatus::Success ||
            math::TryMakeRelative(toPose.Position, toPivot, MAX_PIVOT_BLEND_OFFSET, toOffset) !=
                math::MathStatus::Success)
        {
            return CameraStatus::OutOfRange;
        }
        const math::Vector3 local = math::Lerp(math::Rotate(math::Conjugate(fromPose.Orientation), fromOffset),
                                               math::Rotate(math::Conjugate(toPose.Orientation), toOffset),
                                               static_cast<float32>(weight));
        eye = pivot + Widen(math::Rotate(orientation, local));
    }
    if (math::IsFinite(eye) == false || math::IsFinite(pivot) == false)
    {
        return CameraStatus::OutOfRange;
    }
    outPose = { .Position = eye, .Orientation = orientation };
    outPivot = pivot;
    return CameraStatus::Success;
}
} // namespace

CameraStatus CameraDirector::TryConfigure(const CameraDirectorSettings& settings) noexcept
{
    if (settings.OutputId == 0 || math::IsFinite(settings.MaximumDeltaSeconds) == false ||
        settings.MaximumDeltaSeconds <= 0)
    {
        return CameraStatus::InvalidInput;
    }
    mSettings = settings;
    Reset();
    return CameraStatus::Success;
}

CameraStatus CameraDirector::SetBaseRig(const CameraRigRequest& request) noexcept
{
    if (ValidateRequest(request) != CameraStatus::Success)
    {
        return CameraStatus::InvalidInput;
    }
    if (mHasBase == true && mBase == request)
    {
        return CameraStatus::Success;
    }
    if (mNextSerial == std::numeric_limits<uint64>::max())
    {
        return CameraStatus::CapacityExceeded;
    }
    mBase = request;
    mBaseSerial = mNextSerial;
    ++mNextSerial;
    mHasBase = true;
    return CameraStatus::Success;
}

CameraEditField CameraDirector::TryEditBaseRig(const CameraRigDefinition& definition) noexcept
{
    if (mHasBase == false)
    {
        return CameraEditField::BaseRig;
    }
    if (definition.Recipe != mBase.Definition.Recipe || definition.Revision <= mBase.Definition.Revision)
    {
        return CameraEditField::RecipeOrRevision;
    }
    if (AreLensesCompatible(mBase.Definition.Lens, definition.Lens) == false ||
        ValidateCameraSample({ .Lens = definition.Lens }) != CameraStatus::Success)
    {
        return CameraEditField::Lens;
    }
    if (AreFramingParametersValid(definition.Framing, definition.Lens) == false)
    {
        return CameraEditField::Framing;
    }
    if (ValidateCameraRigDefinition(definition) != CameraStatus::Success)
    {
        return CameraEditField::Definition;
    }
    mBase.Definition = definition;
    return CameraEditField::None;
}

CameraStatus CameraDirector::AcquireOverride(uint64 ownerId,
                                             const CameraRigRequest& request,
                                             int32 priority,
                                             CameraOverrideToken& outToken) noexcept
{
    if (ValidateRequest(request) != CameraStatus::Success || ownerId == 0)
    {
        return CameraStatus::InvalidInput;
    }
    if (mNextSerial == std::numeric_limits<uint64>::max())
    {
        return CameraStatus::CapacityExceeded;
    }
    for (usize slot = 0; slot < MAX_CAMERA_OVERRIDES; ++slot)
    {
        OverrideSlot& record = mOverrides[slot];
        // A slot whose generation is exhausted retires rather than wrapping into an old token.
        if (record.IsActive == true || record.Generation == MAX_CAMERA_OVERRIDE_GENERATION)
        {
            continue;
        }
        ++record.Generation;
        record.Request = request;
        record.Serial = mNextSerial;
        record.OwnerId = ownerId;
        record.Priority = priority;
        record.IsActive = true;
        ++mNextSerial;
        outToken =
        {
            .OutputId = mSettings.OutputId,
            .Slot = static_cast<uint32>(slot),
            .Generation = record.Generation,
        };
        return CameraStatus::Success;
    }
    return CameraStatus::CapacityExceeded;
}

CameraStatus CameraDirector::ReleaseOverride(const CameraOverrideToken& token,
                                             const CameraTransition& transition) noexcept
{
    if (token.OutputId != mSettings.OutputId || token.Slot >= MAX_CAMERA_OVERRIDES || token.Generation == 0)
    {
        return CameraStatus::StaleHandle;
    }
    OverrideSlot& record = mOverrides[token.Slot];
    if (record.IsActive == false || record.Generation != token.Generation)
    {
        return CameraStatus::StaleHandle;
    }
    if (ValidateTransition(transition) != CameraStatus::Success)
    {
        return CameraStatus::InvalidInput;
    }
    record.IsActive = false;
    mHistory.HasRevealTransition = true;
    mHistory.RevealTransition = transition;
    return CameraStatus::Success;
}

usize CameraDirector::RevokeOverridesOwnedBy(uint64 ownerId, const CameraTransition& transition) noexcept
{
    if (ownerId == 0 || ValidateTransition(transition) != CameraStatus::Success)
    {
        return 0;
    }
    usize count = 0;
    for (OverrideSlot& record : mOverrides)
    {
        if (record.IsActive == true && record.OwnerId == ownerId)
        {
            record.IsActive = false;
            ++count;
        }
    }
    if (count != 0)
    {
        mHistory.HasRevealTransition = true;
        mHistory.RevealTransition = transition;
    }
    return count;
}

void CameraDirector::RequestCut() noexcept
{
    mHistory.IsCutPending = true;
}

void CameraDirector::Reset() noexcept
{
    mHasBase = false;
    mBase = {};
    mBaseSerial = 0;
    mImpulses = {};
    mLastImpulseId = 0;
    mImpulseWorldRevision = 0;
    for (OverrideSlot& record : mOverrides)
    {
        record.IsActive = false;
    }
    const uint64 revision = mHistory.DiscontinuityRevision;
    mHistory = {};
    mHistory.DiscontinuityRevision = revision;
}

bool CameraDirector::HasPublished() const noexcept
{
    return mHistory.HasPublished;
}

const CameraSample& CameraDirector::GetPublished() const noexcept
{
    return mHistory.Published;
}

CameraStatus CameraDirector::TryUpdate(const CameraFrameInput& input,
                                       CameraSample& outSample,
                                       CameraDirectorTrace* traceOrNull) noexcept
{
    const CameraStatus status = tryAdvance(input, outSample, traceOrNull);
    if (status != CameraStatus::Success)
    {
        // The next accepted update re-primes instead of treating this gap as continuous time.
        mHistory.HasFailedSinceCommit = true;
    }
    return status;
}

bool CameraDirector::selectRequest(Selection& outSelection) const noexcept
{
    const uint64 incumbent = mHistory.SelectedSerial;
    usize best = MAX_CAMERA_OVERRIDES;
    for (usize slot = 0; slot < MAX_CAMERA_OVERRIDES; ++slot)
    {
        const OverrideSlot& record = mOverrides[slot];
        if (record.IsActive == false)
        {
            continue;
        }
        if (best == MAX_CAMERA_OVERRIDES)
        {
            best = slot;
            continue;
        }
        const OverrideSlot& current = mOverrides[best];
        const bool isHigher = record.Priority > current.Priority;
        const bool isTied = record.Priority == current.Priority;
        // Equal priority keeps the incumbent; otherwise the most recent acquisition wins the tie.
        const bool isTieWon = isTied == true && current.Serial != incumbent &&
                              (record.Serial == incumbent || record.Serial > current.Serial);
        if (isHigher == true || isTieWon == true)
        {
            best = slot;
        }
    }
    if (best != MAX_CAMERA_OVERRIDES)
    {
        const OverrideSlot& record = mOverrides[best];
        outSelection =
        {
            .Serial = record.Serial,
            .RequestOrNull = &record.Request,
            .IsOverride = true,
            .Slot = static_cast<uint32>(best),
        };
        return true;
    }
    if (mHasBase == true)
    {
        outSelection = { .Serial = mBaseSerial, .RequestOrNull = &mBase };
        return true;
    }
    return false;
}

CameraStatus CameraDirector::tryAdvance(const CameraFrameInput& input,
                                        CameraSample& outSample,
                                        CameraDirectorTrace* traceOrNull) noexcept
{
    if (math::IsFinite(input.DeltaSeconds) == false || input.DeltaSeconds < 0 || input.Targets.IsValid() == false ||
        input.PreviousTick > input.CurrentTick || math::IsFinite(input.RenderAlpha) == false || input.RenderAlpha < 0 ||
        input.RenderAlpha > 1 || ValidateControlView(input.Control) != CameraStatus::Success)
    {
        return CameraStatus::InvalidInput;
    }
    for (const CameraTargetSample& target : input.Targets)
    {
        if (target.BindingId == 0 || math::IsFinite(target.Position) == false)
        {
            return CameraStatus::InvalidInput;
        }
    }
    Selection selection;
    if (selectRequest(selection) == false)
    {
        return CameraStatus::NoSelection;
    }
    const CameraRigRequest& request = *selection.RequestOrNull;
    const CameraFramingParameters& framing = request.Definition.Framing;
    if (framing.IsEnabled == true)
    {
        const CameraStatus framingStatus = ValidateFramingTargets(input.FramingTargets, input.ViewportAspect);
        if (framingStatus != CameraStatus::Success)
        {
            return framingStatus;
        }
    }
    const float64 applied = math::Min(input.DeltaSeconds, static_cast<float64>(mSettings.MaximumDeltaSeconds));

    // Every change happens on a copy, committed only after the sample validates.
    History history = mHistory;
    CameraCutReason cut = CameraCutReason::None;
    if (history.HasPublished == false)
    {
        cut = CameraCutReason::FirstPublication;
    }
    else if (history.HasFailedSinceCommit == true)
    {
        cut = CameraCutReason::Recovery;
    }
    else if (input.WorldRevision != history.WorldRevision)
    {
        cut = CameraCutReason::WorldDiscontinuity;
    }
    else if (history.IsCutPending == true)
    {
        cut = CameraCutReason::Requested;
    }
    if (selection.Serial != history.SelectedSerial)
    {
        // A request made since the last publication enters with its own transition; a rig revealed by a release
        // enters with the release's transition.
        const bool isNewRequest = selection.Serial > history.CommittedSerial;
        const CameraTransition transition = isNewRequest == true || history.HasRevealTransition == false
                                                ? request.Transition
                                                : history.RevealTransition;
        if (cut == CameraCutReason::None && transition.DurationSeconds == 0)
        {
            cut = CameraCutReason::ZeroDuration;
        }
        if (cut == CameraCutReason::None &&
            AreLensesCompatible(history.Published.Lens, request.Definition.Lens) == false)
        {
            cut = CameraCutReason::IncompatibleLens;
        }
        if (cut == CameraCutReason::None)
        {
            if (history.Outgoing == OutgoingKind::None)
            {
                history.Previous = history.Incoming;
                history.Outgoing = OutgoingKind::Live;
            }
            else
            {
                // Interrupted blend: start exactly from what was last shown.
                history.Previous.Sample = history.Stable;
                history.Previous.Pivot = history.PublishedPivot;
                history.Outgoing = OutgoingKind::Frozen;
            }
            history.Blend = transition;
            history.BlendElapsedSeconds = 0;
        }
        history.Incoming = { .Request = request };
        history.SelectedSerial = selection.Serial;
    }
    history.Incoming.Request = request;
    if (cut != CameraCutReason::None)
    {
        history.Outgoing = OutgoingKind::None;
        history.Incoming.State = {};
    }

    CameraUpdateContext context
    {
        .OutputId = mSettings.OutputId,
        .PreviousTick = input.PreviousTick,
        .CurrentTick = input.CurrentTick,
        .RenderAlpha = input.RenderAlpha,
        .PresentationSequence = input.PresentationSequence,
        .DiscontinuityRevision = history.DiscontinuityRevision,
        .Control = input.Control,
        .View =
        {
            .ViewportAspect = input.ViewportAspect,
            .HasMeterReading = input.HasMeterReading,
            .MeterExposureValue100 = input.MeterExposureValue100,
        },
    };
    Endpoint& incoming = history.Incoming;
    const bool wasPrimed = incoming.State.IsPrimed;
    CameraTrace incomingTrace;
    const CameraStatus status = TryAdvanceCameraRig(incoming.Request.Definition,
                                                    context,
                                                    FindTarget(input.Targets, incoming.Request.BindingId),
                                                    applied,
                                                    incoming.State,
                                                    incoming.Sample,
                                                    &incomingTrace);
    if (status != CameraStatus::Success)
    {
        return status;
    }
    incoming.Pivot = incomingTrace.Pivot;
    if (cut == CameraCutReason::None && wasPrimed == true && incomingTrace.IsReprimed == true)
    {
        cut = CameraCutReason::TargetDiscontinuity;
        history.Outgoing = OutgoingKind::None;
    }

    if (history.Outgoing == OutgoingKind::Live)
    {
        // The outgoing rig is optional: losing or teleporting its target freezes it instead of failing.
        Endpoint outgoing = history.Previous;
        CameraTrace outgoingTrace;
        const CameraStatus outgoingStatus = TryAdvanceCameraRig(outgoing.Request.Definition,
                                                                context,
                                                                FindTarget(input.Targets, outgoing.Request.BindingId),
                                                                applied,
                                                                outgoing.State,
                                                                outgoing.Sample,
                                                                &outgoingTrace);
        if (outgoingStatus == CameraStatus::Success && outgoingTrace.IsReprimed == false)
        {
            outgoing.Pivot = outgoingTrace.Pivot;
            history.Previous = outgoing;
        }
        else
        {
            history.Outgoing = OutgoingKind::Frozen;
        }
    }

    CameraSample result = incoming.Sample;
    math::Vector3d pivot = incoming.Pivot;
    float32 weight = 1.0F;
    const bool isOutgoingFrozen = history.Outgoing == OutgoingKind::Frozen;
    bool isBlending = false;
    if (history.Outgoing != OutgoingKind::None)
    {
        history.BlendElapsedSeconds += applied;
        const float64 duration = static_cast<float64>(history.Blend.DurationSeconds);
        const float64 time = duration > 0 ? math::Min(history.BlendElapsedSeconds / duration, 1.0) : 1.0;
        const float64 eased = Ease(history.Blend.Easing, time);
        weight = static_cast<float32>(eased);
        if (time >= 1.0)
        {
            history.Outgoing = OutgoingKind::None;
        }
        else
        {
            const Endpoint& outgoing = history.Previous;
            if (TryBlendPose(outgoing.Sample.Pose,
                             outgoing.Pivot,
                             incoming.Sample.Pose,
                             incoming.Pivot,
                             eased,
                             history.Blend,
                             result.Pose,
                             pivot) != CameraStatus::Success ||
                TryBlendLens(outgoing.Sample.Lens, incoming.Sample.Lens, eased, result.Lens) != CameraStatus::Success)
            {
                return CameraStatus::OutOfRange;
            }
            result.Optics = BlendCameraOptics(outgoing.Sample.Optics, incoming.Sample.Optics, eased);
            isBlending = true;
        }
    }

    CameraFramingLimit framingLimit = CameraFramingLimit::None;
    if (framing.IsEnabled == true)
    {
        framingLimit = FitCameraFraming(framing, input, result);
    }
    // A blend or group framing may have changed the field of view after the optics were resolved.
    RefitCameraOptics(result.Lens, result.Optics);

    const CameraCollisionParameters& collision = incoming.Request.Definition.Collision;
    CameraCollisionResult collisionResult;
    if (collision.IsEnabled == true)
    {
        if (input.CollisionQueriesOrNull == nullptr)
        {
            return CameraStatus::QueryUnavailable;
        }
        if (cut != CameraCutReason::None)
        {
            // A cut has no continuous path from the last safe eye: re-prime the collision history too.
            history.Collision = {};
        }
        else if (collision.RegionBounds.IsEnabled == true && history.Collision.IsPrimed == false)
        {
            // A continuous transition into a bounded rig still starts at the last stable eye.
            history.Collision =
            {
                .IsPrimed = true,
                .SafeEyeWorld = history.Stable.Pose.Position,
                .Candidate = CameraCollisionCandidate::HeldPose,
            };
        }
        const CameraStatus collisionStatus = TrySolveCameraCollision(
            {
                .AnchorWorld = pivot,
                .Desired = result.Pose,
                .Lens = result.Lens,
                .ViewportAspect = input.ViewportAspect,
                .DeltaSeconds = applied,
                .Parameters = collision,
                .VisibilityTargets = input.VisibilityTargets,
            },
            *input.CollisionQueriesOrNull,
            history.Collision,
            collisionResult);
        if (collisionStatus != CameraStatus::Success)
        {
            return collisionStatus;
        }
        result.Pose = collisionResult.Pose;
        if (cut == CameraCutReason::None && collisionResult.IsCut == true)
        {
            cut = CameraCutReason::CollisionCorrection;
        }
    }
    else
    {
        history.Collision = {};
    }

    const uint64 revision = history.DiscontinuityRevision + (cut != CameraCutReason::None ? 1 : 0);
    result.OutputId = mSettings.OutputId;
    result.DefinitionRevision = incoming.Request.Definition.Revision;
    result.PreviousTick = input.PreviousTick;
    result.CurrentTick = input.CurrentTick;
    result.RenderAlpha = input.RenderAlpha;
    result.PresentationSequence = input.PresentationSequence;
    result.DiscontinuityRevision = revision;
    if (ValidateCameraSample(result) != CameraStatus::Success)
    {
        return CameraStatus::OutOfRange;
    }

    const CameraSample stable = result;
    const CameraFramingTrace framingTrace = MeasureCameraFraming(framing, input, stable, framingLimit);
    bool isEffectSuppressed = false;
    advanceEffects(input, applied, collision, result, isEffectSuppressed);
    history.HasPublished = true;
    history.Published = result;
    history.Stable = stable;
    history.PublishedPivot = pivot;
    history.DiscontinuityRevision = revision;
    history.WorldRevision = input.WorldRevision;
    history.CommittedSerial = mNextSerial - 1;
    history.IsCutPending = false;
    history.HasFailedSinceCommit = false;
    history.HasRevealTransition = false;
    const CameraDirectorTrace checkpoint
    {
        .SelectedRequest = selection.Serial,
        .IsOverrideSelected = selection.IsOverride,
        .OverrideSlot = selection.Slot,
        .CutReason = cut,
        .IsBlending = isBlending,
        .IsOutgoingFrozen = isBlending == true && isOutgoingFrozen == true,
        .BlendWeight = isBlending == true ? weight : 1.0F,
        .AppliedDeltaSeconds = applied,
        .DiscardedDeltaSeconds = input.DeltaSeconds - applied,
        .Incoming = incomingTrace,
        .IsCollisionSolved = collision.IsEnabled,
        .Collision = collisionResult,
        .Outgoing = isBlending == true ? history.Previous.Sample : CameraSample{},
        .Stable = stable,
        .Framing = framingTrace,
        .IsEffectSuppressed = isEffectSuppressed,
        .Published = result,
    };
    mHistory = history;
    outSample = result;
    if (traceOrNull != nullptr)
    {
        *traceOrNull = checkpoint;
    }
    return CameraStatus::Success;
}
} // namespace ludus::gameplay::camera
