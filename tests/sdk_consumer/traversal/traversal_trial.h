#pragma once

#include "traversal_fixture.h"

#include <ludus/foundation/base/compiler.h>

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/control.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>

namespace ludus::gameplay::traversal::fixture
{
namespace camera = gameplay::camera;

enum class StepCue : uint8
{
    Hidden,
    Prompt,
    LandingPreview,
    NeedFreeHand,
    NeedHelper,
    Obstructed,
};

// Thanks to Andreea Muresan, Jess McIntosh and Kasper Hornbæk, “Using Feedforward to Reveal Interaction
// Possibilities in Virtual Reality,” TOCHI 30(6), article 82, https://doi.org/10.1145/3603623.
// The optional cue exposes the intended landing and current availability. Only a completed request commits the route.
// The sample uses Dolomites Milestone 1's reversible bag handoff rule.
class Trial final
{
public:
    [[nodiscard]] bool Start(LandingLayout layout, bool isShort, bool shouldStartAtLedge) noexcept
    {
        const WalkingDimensions dimensions = isShort == true ? MakeShortDimensions() : WalkingDimensions{};
        Vector3d eyeWorld = shouldStartAtLedge == true ? LEDGE_APPROACH_EYE_WORLD : TUNNEL_SPAWN_EYE_WORLD;
        eyeWorld.Y += dimensions.Standing.EyeHeightMetres - STANDING_EYE_HEIGHT_METRES;
        const Room room(layout);
        if (room.Start(mWalk, eyeWorld, dimensions) != WalkingController::StartStatus::Ready)
        {
            return false;
        }
        mRoom = room;
        mDimensions = dimensions;
        mUpdate = mWalk.Advance({}, 0);
        mAim = { .Yaw = -math::kHalfPiF };
        mIsPreviewOpen = false;
        mIsStepHeld = false;
        mShouldWaitForStepRelease = false;
        mHasFreeHand = true;
        mHasHelper = true;
        mCompletedSteps = 0;
        mStepFeedback = AssistedStepResult::None;
        mStanceFeedback = StanceResult::None;
        return true;
    }

    [[nodiscard]] bool ReplaceLandingLayout(LandingLayout layout) noexcept
    {
        if (mUpdate.Stance != WalkingStance::Standing ||
            mWalk.PreviewAssistedStep(MakeContext()) == AssistedStepResult::Unavailable)
        {
            return false;
        }
        const Room room(layout);
        if (room.Start(mWalk, mUpdate.EyeWorld, mDimensions) != WalkingController::StartStatus::Ready)
        {
            return false;
        }
        mRoom = room;
        mShouldWaitForStepRelease = mIsStepHeld;
        mStepFeedback = AssistedStepResult::None;
        return true;
    }

    [[nodiscard]] bool ApplyLook(math::Vector2 displacement) noexcept
    {
        return camera::TryAdvanceControlView(mAim, { .PointerDelta = displacement }, {}, 0, mAim) ==
               camera::CameraStatus::Success;
    }

    [[nodiscard]] Vector3 GetForwardWorld() const noexcept
    {
        math::Quaternion orientation;
        if (camera::TryComputeControlOrientation(mAim, orientation) == camera::CameraStatus::Success)
        {
            return math::Rotate(orientation, {0, 0, -1});
        }
        return {1, 0, 0};
    }

    [[nodiscard]] Vector3d ComputeVelocityWorld(math::Vector2 movement) const noexcept
    {
        Vector3 forwardWorld;
        if (camera::TryComputeMovementForward(mAim, forwardWorld) != camera::CameraStatus::Success)
        {
            return {};
        }
        const Vector3 rightWorld = math::Cross(forwardWorld, {0, 1, 0});
        Vector3 directionWorld = rightWorld * movement.X + forwardWorld * movement.Y;
        if (math::TryNormalize(directionWorld, directionWorld) != math::MathStatus::Success)
        {
            return {};
        }
        return Vector3d{static_cast<float64>(directionWorld.X), 0, static_cast<float64>(directionWorld.Z)} *
               WALK_SPEED_METRES_PER_SECOND;
    }

    [[nodiscard]] WalkingUpdate Advance(WalkingInput input, float64 deltaSeconds) noexcept
    {
        mIsStepHeld = input.IsAssistedStepHeld;
        mShouldWaitForStepRelease = mShouldWaitForStepRelease == true && mIsStepHeld == true;
        if (mShouldWaitForStepRelease == true)
        {
            input.IsAssistedStepHeld = false;
        }
        input.AssistedStep = MakeContext(mHasHelper == true && mHasFreeHand == true);
        mUpdate = mWalk.Advance(input, deltaSeconds);
        // Keep feedback through idle ticks without changing the controller's one-shot results.
        if (mUpdate.AssistedStep != AssistedStepResult::None || mUpdate.StanceChange != StanceResult::None)
        {
            mStepFeedback = mUpdate.AssistedStep;
            mStanceFeedback = mStepFeedback == AssistedStepResult::None ? mUpdate.StanceChange : StanceResult::None;
        }
        if (mUpdate.AssistedStep == AssistedStepResult::Completed)
        {
            ++mCompletedSteps;
        }
        if (mIsPreviewOpen == true && mWalk.PreviewAssistedStep(input.AssistedStep) == AssistedStepResult::Unavailable)
        {
            mIsPreviewOpen = false;
        }
        return mUpdate;
    }

    [[nodiscard]] StepCue GetCue() const noexcept
    {
        const AssistedStepResult result =
            mWalk.PreviewAssistedStep(MakeContext(mHasHelper == true && mHasFreeHand == true));
        if (result == AssistedStepResult::Unavailable)
        {
            return StepCue::Hidden;
        }
        if (mIsPreviewOpen == false)
        {
            return StepCue::Prompt;
        }
        if (result == AssistedStepResult::Ineligible)
        {
            return mHasFreeHand == true ? StepCue::NeedHelper : StepCue::NeedFreeHand;
        }
        return result == AssistedStepResult::Ready ? StepCue::LandingPreview : StepCue::Obstructed;
    }

    void TogglePreview() noexcept
    {
        mIsPreviewOpen = mIsPreviewOpen == false && GetCue() != StepCue::Hidden;
    }

    LUDUS_INLINE void DismissPreview() noexcept
    {
        mIsPreviewOpen = false;
    }
    LUDUS_INLINE void SetHelperAvailable(bool hasHelper) noexcept
    {
        if (mHasHelper != hasHelper)
        {
            mHasHelper = hasHelper;
            mStepFeedback = AssistedStepResult::None;
        }
    }
    LUDUS_INLINE void SetFreeHand(bool hasFreeHand) noexcept
    {
        if (mHasFreeHand != hasFreeHand)
        {
            mHasFreeHand = hasFreeHand;
            mStepFeedback = AssistedStepResult::None;
        }
    }
    [[nodiscard]] LUDUS_INLINE bool HasHelper() const noexcept
    {
        return mHasHelper;
    }
    [[nodiscard]] LUDUS_INLINE bool HasFreeHand() const noexcept
    {
        return mHasFreeHand;
    }
    [[nodiscard]] LUDUS_INLINE AssistedStepResult GetStepFeedback() const noexcept
    {
        return mStepFeedback;
    }
    [[nodiscard]] LUDUS_INLINE StanceResult GetStanceFeedback() const noexcept
    {
        return mStanceFeedback;
    }
    [[nodiscard]] LUDUS_INLINE const WalkingUpdate& GetUpdate() const noexcept
    {
        return mUpdate;
    }
    [[nodiscard]] LUDUS_INLINE const Room& GetRoom() const noexcept
    {
        return mRoom;
    }
    [[nodiscard]] LUDUS_INLINE usize GetCompletedSteps() const noexcept
    {
        return mCompletedSteps;
    }

private:
    WalkingController mWalk;
    Room mRoom;
    WalkingDimensions mDimensions;
    WalkingUpdate mUpdate;
    AssistedStepResult mStepFeedback = AssistedStepResult::None;
    StanceResult mStanceFeedback = StanceResult::None;
    camera::CameraControlView mAim;
    usize mCompletedSteps = 0;
    bool mIsPreviewOpen = false;
    bool mIsStepHeld = false;
    bool mShouldWaitForStepRelease = false;
    bool mHasFreeHand = true;
    bool mHasHelper = true;
};
} // namespace ludus::gameplay::traversal::fixture
