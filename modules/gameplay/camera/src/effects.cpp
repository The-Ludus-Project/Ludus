#include <ludus/gameplay/camera/director.hpp>

#include <ludus/foundation/math/addressed_random.hpp>
#include <ludus/foundation/math/scalar.hpp>

namespace ludus::gameplay::camera
{
namespace math = foundation::math;
using foundation::float32;
using foundation::float64;
using foundation::uint32;

namespace
{
constexpr uint32 CAMERA_IMPULSE_RANDOM_DOMAIN = 0x43414D49;
constexpr float32 MAX_EFFECT_TRANSLATION = 1.0F;
constexpr float32 MAX_EFFECT_ANGLE = 0.25F;
constexpr float64 EFFECT_CYCLES = 2.0;

[[nodiscard]] bool IsComfortScale(float32 value) noexcept
{
    return math::IsFinite(value) == true && value >= 0 && value <= 1;
}

[[nodiscard]] math::Vector3 LimitMagnitude(math::Vector3 value, float32 maximum) noexcept
{
    const float32 length = math::Length(value);
    return length > maximum ? value * (maximum / length) : value;
}
} // namespace

CameraStatus CameraDirector::TrySetComfort(const CameraComfortSettings& settings) noexcept
{
    if (IsComfortScale(settings.Translation) == false || IsComfortScale(settings.AimRotation) == false ||
        IsComfortScale(settings.Roll) == false)
    {
        return CameraStatus::InvalidInput;
    }
    mComfort = settings;
    return CameraStatus::Success;
}

CameraStatus CameraDirector::AddImpulse(const CameraImpulse& impulse) noexcept
{
    if (impulse.EventId == 0 || math::IsFinite(impulse.DurationSeconds) == false || impulse.DurationSeconds <= 0 ||
        math::IsFinite(impulse.TranslationLocal) == false || math::IsFinite(impulse.RotationLocal) == false ||
        math::Length(impulse.TranslationLocal) > MAX_EFFECT_TRANSLATION ||
        math::Length(impulse.RotationLocal) > MAX_EFFECT_ANGLE)
    {
        return CameraStatus::InvalidInput;
    }
    if (impulse.WorldRevision < mImpulseWorldRevision)
    {
        return CameraStatus::StaleHandle;
    }
    if (impulse.WorldRevision == mImpulseWorldRevision && impulse.EventId <= mLastImpulseId)
    {
        return CameraStatus::Success;
    }
    math::RandomKey key;
    if (math::TryMakeRandomKey(impulse.Seed, CAMERA_IMPULSE_RANDOM_DOMAIN, key) != math::MathStatus::Success)
    {
        return CameraStatus::InvalidInput;
    }
    const float64 phase = math::kTau * static_cast<float64>(math::SampleFloat01(key, { .Scope = impulse.EventId }));
    if (impulse.WorldRevision > mImpulseWorldRevision)
    {
        mImpulses = {};
        mImpulseWorldRevision = impulse.WorldRevision;
    }
    for (ImpulseSlot& slot : mImpulses)
    {
        if (slot.Impulse.EventId == 0)
        {
            slot = { .Impulse = impulse, .PhaseRadians = phase };
            mLastImpulseId = impulse.EventId;
            return CameraStatus::Success;
        }
    }
    return CameraStatus::CapacityExceeded;
}

bool CameraDirector::shouldSuppressEffect(const CameraSample& stable,
                                          const CameraSample& effected,
                                          const CameraFrameInput& input,
                                          const CameraCollisionParameters& collision) const noexcept
{
    if (ValidateCameraSample(effected) != CameraStatus::Success)
    {
        return true;
    }
    if (collision.IsEnabled == false || stable.Pose.Position == effected.Pose.Position)
    {
        // The C2 spherical guard already covers any orientation at this eye with the same lens.
        return false;
    }
    if (collision.RegionBounds.IsEyeAllowed(effected.Pose.Position) == false)
    {
        return true;
    }
    float64 radius = 0;
    if (TryComputeCameraGuardRadius(effected.Lens, input.ViewportAspect, collision, radius) != CameraStatus::Success)
    {
        return true;
    }
    const CameraCollisionQueries* queriesOrNull = input.CollisionQueriesOrNull;
    if (queriesOrNull == nullptr)
    {
        return true;
    }
    CameraSweepResult sweep;
    CameraOverlapResult overlap;
    return queriesOrNull->TrySweepSphere(
               {
                   .StartWorld = stable.Pose.Position,
                   .TranslationWorld = effected.Pose.Position - stable.Pose.Position,
                   .Radius = radius,
               },
               sweep) != CameraQueryStatus::Success ||
           sweep.Outcome != CameraSweepOutcome::Clear || sweep.Fraction != 1 ||
           queriesOrNull->TryOverlapSphere({ .CenterWorld = effected.Pose.Position, .Radius = radius }, overlap) !=
               CameraQueryStatus::Success ||
           overlap.IsOverlapping == true;
}

void CameraDirector::advanceEffects(const CameraFrameInput& input,
                                    float64 deltaSeconds,
                                    const CameraCollisionParameters& collision,
                                    CameraSample& inoutSample,
                                    bool& outIsSuppressed) noexcept
{
    if (input.WorldRevision > mImpulseWorldRevision)
    {
        mImpulses = {};
        mImpulseWorldRevision = input.WorldRevision;
        mLastImpulseId = 0;
    }
    outIsSuppressed = false;
    if (input.WorldRevision != mImpulseWorldRevision)
    {
        return;
    }
    math::Vector3 translationLocal{};
    math::Vector3 rotationLocal{};
    for (ImpulseSlot& slot : mImpulses)
    {
        if (slot.Impulse.EventId == 0)
        {
            continue;
        }
        slot.AgeSeconds += deltaSeconds;
        const float64 age = slot.AgeSeconds / static_cast<float64>(slot.Impulse.DurationSeconds);
        if (age >= 1)
        {
            slot = {};
            continue;
        }
        const float64 fade = math::Sin(math::kPi * age);
        const float32 weight =
            static_cast<float32>(fade * fade * math::Cos(slot.PhaseRadians + math::kTau * EFFECT_CYCLES * age));
        translationLocal = translationLocal + slot.Impulse.TranslationLocal * weight;
        rotationLocal = rotationLocal + slot.Impulse.RotationLocal * weight;
    }
    translationLocal = LimitMagnitude(translationLocal * mComfort.Translation, MAX_EFFECT_TRANSLATION);
    rotationLocal = LimitMagnitude({rotationLocal.X * mComfort.AimRotation,
                                    rotationLocal.Y * mComfort.AimRotation,
                                    rotationLocal.Z * mComfort.Roll},
                                   MAX_EFFECT_ANGLE);
    if (translationLocal == math::Vector3{} && rotationLocal == math::Vector3{})
    {
        return;
    }
    CameraSample effected = inoutSample;
    const math::Vector3 translationWorld = math::Rotate(effected.Pose.Orientation, translationLocal);
    effected.Pose.Position = effected.Pose.Position + math::Vector3d{static_cast<float64>(translationWorld.X),
                                                                     static_cast<float64>(translationWorld.Y),
                                                                     static_cast<float64>(translationWorld.Z)};
    if (rotationLocal != math::Vector3{})
    {
        math::Quaternion offset;
        if (math::TryFromAxisAngle(rotationLocal, math::Length(rotationLocal), offset) != math::MathStatus::Success ||
            math::TryNormalize(effected.Pose.Orientation * offset, effected.Pose.Orientation) !=
                math::MathStatus::Success)
        {
            outIsSuppressed = true;
            return;
        }
    }
    outIsSuppressed = shouldSuppressEffect(inoutSample, effected, input, collision);
    if (outIsSuppressed == false)
    {
        inoutSample = effected;
    }
}
} // namespace ludus::gameplay::camera
