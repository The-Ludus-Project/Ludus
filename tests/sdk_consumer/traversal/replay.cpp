#include "traversal_trial.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>

using namespace ludus::gameplay::traversal;
using namespace ludus::gameplay::traversal::fixture;
using namespace ludus::foundation;

int main()
{
    Trial trial;
    LUDUS_REQUIRE(trial.Start(LandingLayout::Clear, false, true) == true);
    const WalkingUpdate approach = trial.GetUpdate();
    LUDUS_REQUIRE(trial.GetCue() == StepCue::Prompt);
    trial.TogglePreview();
    LUDUS_REQUIRE(trial.GetCue() == StepCue::LandingPreview);
    LUDUS_REQUIRE(trial.GetUpdate().EyeWorld == approach.EyeWorld && trial.GetCompletedSteps() == 0);

    trial.SetHelperAvailable(false);
    LUDUS_REQUIRE(trial.GetCue() == StepCue::NeedHelper);
    const math::Vector3 initialForwardWorld = trial.GetForwardWorld();
    constexpr math::Vector2 POINTER_DISPLACEMENT{8, 4};
    LUDUS_REQUIRE(trial.ApplyLook(POINTER_DISPLACEMENT) == true);
    LUDUS_REQUIRE(trial.GetForwardWorld() != initialForwardWorld);
    constexpr WalkingInput STEP_INPUT{ .IsAssistedStepHeld = true };
    LUDUS_REQUIRE(trial.Advance(STEP_INPUT, TICK_SECONDS).AssistedStep == AssistedStepResult::Ineligible);
    LUDUS_REQUIRE(trial.GetUpdate().EyeWorld == approach.EyeWorld && trial.GetCompletedSteps() == 0);

    LUDUS_REQUIRE(trial.GetStepFeedback() == AssistedStepResult::Ineligible);
    trial.SetHelperAvailable(false);
    trial.SetFreeHand(true);
    LUDUS_REQUIRE(trial.Advance({}, TICK_SECONDS).AssistedStep == AssistedStepResult::None);
    LUDUS_REQUIRE(trial.GetStepFeedback() == AssistedStepResult::Ineligible);

    // In the P, H, E, H, B walkthrough, restoring the helper clears the denial before the landing changes.
    trial.SetHelperAvailable(true);
    LUDUS_REQUIRE(trial.GetCue() == StepCue::LandingPreview && trial.GetStepFeedback() == AssistedStepResult::None);
    const WalkingUpdate beforeObstruction = trial.GetUpdate();
    LUDUS_REQUIRE(trial.ReplaceLandingLayout(LandingLayout::Blocked) == true);
    LUDUS_REQUIRE(trial.GetCue() == StepCue::Obstructed && trial.GetStepFeedback() == AssistedStepResult::None);
    LUDUS_REQUIRE(trial.GetUpdate().EyeWorld == beforeObstruction.EyeWorld && trial.GetCompletedSteps() == 0);
    LUDUS_REQUIRE(trial.Advance({}, TICK_SECONDS).AssistedStep == AssistedStepResult::None);
    LUDUS_REQUIRE(trial.Advance(STEP_INPUT, TICK_SECONDS).AssistedStep == AssistedStepResult::LandingObstructed);
    LUDUS_REQUIRE(trial.GetUpdate().EyeWorld == beforeObstruction.EyeWorld && trial.GetCompletedSteps() == 0);
    LUDUS_REQUIRE(trial.GetStepFeedback() == AssistedStepResult::LandingObstructed);
    LUDUS_REQUIRE(trial.ReplaceLandingLayout(LandingLayout::Clear) == true);
    LUDUS_REQUIRE(trial.GetCue() == StepCue::LandingPreview && trial.GetStepFeedback() == AssistedStepResult::None);
    LUDUS_REQUIRE(trial.Advance(STEP_INPUT, TICK_SECONDS).AssistedStep == AssistedStepResult::None);
    LUDUS_REQUIRE(trial.GetCompletedSteps() == 0);

    trial.SetFreeHand(false);
    LUDUS_REQUIRE(trial.GetCue() == StepCue::NeedFreeHand);
    LUDUS_REQUIRE(trial.Advance({}, TICK_SECONDS).AssistedStep == AssistedStepResult::None);
    LUDUS_REQUIRE(trial.Advance(STEP_INPUT, TICK_SECONDS).AssistedStep == AssistedStepResult::Ineligible);
    LUDUS_REQUIRE(trial.GetStepFeedback() == AssistedStepResult::Ineligible);
    trial.SetFreeHand(true);
    LUDUS_REQUIRE(trial.GetCue() == StepCue::LandingPreview && trial.GetStepFeedback() == AssistedStepResult::None);

    trial.DismissPreview();
    LUDUS_REQUIRE(trial.GetCue() == StepCue::Prompt);
    LUDUS_REQUIRE(trial.Advance({}, TICK_SECONDS).AssistedStep == AssistedStepResult::None);
    LUDUS_REQUIRE(trial.Advance(STEP_INPUT, TICK_SECONDS).AssistedStep == AssistedStepResult::Completed);
    LUDUS_REQUIRE(trial.GetCompletedSteps() == 1 && trial.GetCue() == StepCue::Hidden);
    LUDUS_REQUIRE(trial.Advance(STEP_INPUT, TICK_SECONDS).AssistedStep == AssistedStepResult::None);
    LUDUS_REQUIRE(trial.GetCompletedSteps() == 1 && trial.GetStepFeedback() == AssistedStepResult::Completed);

    LUDUS_REQUIRE(trial.Start(LandingLayout::Lip, false, true) == true);
    LUDUS_REQUIRE(trial.Advance(STEP_INPUT, TICK_SECONDS).AssistedStep == AssistedStepResult::PathObstructed);
    LUDUS_REQUIRE(trial.GetUpdate().EyeWorld == LEDGE_APPROACH_EYE_WORLD);
    constexpr WalkingInput CROUCH_INPUT{ .Stance = StanceRequest::Crouch };
    LUDUS_REQUIRE(trial.Advance(CROUCH_INPUT, TICK_SECONDS).StanceChange == StanceResult::Applied);
    trial.SetHelperAvailable(false);
    LUDUS_REQUIRE(trial.GetStepFeedback() == AssistedStepResult::None &&
                  trial.GetStanceFeedback() == StanceResult::Applied);
    LUDUS_REQUIRE(trial.Start(LandingLayout::Lip, true, true) == true);
    LUDUS_REQUIRE(trial.GetStanceFeedback() == StanceResult::None);
    LUDUS_REQUIRE(trial.Advance(STEP_INPUT, TICK_SECONDS).AssistedStep == AssistedStepResult::Completed);
    constexpr float64 LANDING_MARGIN_METRES = 0.01;
    LUDUS_REQUIRE(math::Abs(trial.GetUpdate().FeetWorld.X - LANDING_FEET_WORLD.X) <= LANDING_MARGIN_METRES);
    LUDUS_REQUIRE(math::Abs(trial.GetUpdate().FeetWorld.Y - LANDING_FEET_WORLD.Y) <= LANDING_MARGIN_METRES);

    LUDUS_REQUIRE(trial.Start(LandingLayout::Clear, false, true) == true);
    trial.TogglePreview();
    constexpr WalkingInput WALK_AWAY{ .VelocityWorld = {-WALK_SPEED_METRES_PER_SECOND, 0, 0} };
    constexpr float64 SEVERAL_TICKS_SECONDS = 0.1;
    LUDUS_REQUIRE(trial.Advance(WALK_AWAY, SEVERAL_TICKS_SECONDS).AssistedStep == AssistedStepResult::None);
    LUDUS_REQUIRE(trial.Advance(WALK_AWAY, SEVERAL_TICKS_SECONDS).AssistedStep == AssistedStepResult::None);
    LUDUS_REQUIRE(trial.GetCue() == StepCue::Hidden && trial.GetCompletedSteps() == 0);
    constexpr WalkingInput WALK_BACK{ .VelocityWorld = {WALK_SPEED_METRES_PER_SECOND, 0, 0} };
    LUDUS_REQUIRE(trial.Advance(WALK_BACK, SEVERAL_TICKS_SECONDS).AssistedStep == AssistedStepResult::None);
    LUDUS_REQUIRE(trial.Advance(WALK_BACK, SEVERAL_TICKS_SECONDS).AssistedStep == AssistedStepResult::None);
    LUDUS_REQUIRE(trial.GetCue() == StepCue::Prompt && trial.GetCompletedSteps() == 0);
    return 0;
}
