#include "player_flashlight.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>

namespace ludus::first_person
{
using namespace foundation;
namespace
{
LUDUS_DEFINE_LOG_CATEGORY(LOG_FLASHLIGHT, "Flashlight");
}

bool PlayerFlashlight::Open(const PlayableSnapshot& snapshot,
                            const PlayerSpawn& spawn,
                            FlashlightState previous,
                            PlayerScene& inoutScene) noexcept
{
    mState = previous;
    for (const PlayerBehaviorBinding& rule : snapshot.Behaviors)
    {
        if (rule.Player.empty() == true)
        {
            continue;
        }
        while (mLightIndex < inoutScene.Lights.GetSize() &&
               inoutScene.Lights[mLightIndex].SourceId != rule.LightSourceId)
        {
            ++mLightIndex;
        }
        if (mLightIndex == inoutScene.Lights.GetSize() || inoutScene.Lights[mLightIndex].Intensity <= 0 ||
            inoutScene.Lights[mLightIndex].Kind != graphics::renderer::LightKind::Spot)
        {
            LUDUS_LOG_ERROR(LOG_FLASHLIGHT,
                            "{} / Flashlight / Spotlight: choose an enabled Spot Light with positive intensity.",
                            rule.Entity);
            return false;
        }
        graphics::renderer::DirectLight& light = inoutScene.Lights[mLightIndex];
        mIntensity = light.Intensity;
        light.Intensity = 0;
        if (spawn.Entity != rule.Player)
        {
            return true;
        }
        mRuleOrNull = &rule;
        if (previous == FlashlightState::CarriedOn)
        {
            light.Intensity = mIntensity;
        }
        if (snapshot.Manifest.Root().Get("world").String(mPickup.World) == false)
        {
            return false;
        }
        mPickup.Entity = rule.Pickup;
        mPickup.CentreWorld = {static_cast<float64>(rule.PositionWorld.X),
                               static_cast<float64>(rule.PositionWorld.Y),
                               static_cast<float64>(rule.PositionWorld.Z)};
        mPickup.ReachMetres = static_cast<float64>(rule.ReachMetres);
        mPickup.ShouldRetain = true;
        mPickup.IsRetained = previous != FlashlightState::Available;
        break;
    }
    return true;
}

FlashlightState PlayerFlashlight::GetState() const noexcept
{
    return mState;
}

WorldPickup* PlayerFlashlight::GetPickupOrNull() noexcept
{
    return mPickup.Entity.empty() == true ? nullptr : &mPickup;
}

const PlayerBehaviorBinding* PlayerFlashlight::GetPressedOrNull(const input::InputSystem& actions) const noexcept
{
    if (mRuleOrNull == nullptr || mState == FlashlightState::Available)
    {
        return nullptr;
    }
    const input::ActionId action =
        mRuleOrNull->Action == content::scene_format::PLAYABLE_FLASHLIGHT_ACTION ? FLASHLIGHT_ACTION : LANTERN_ACTION;
    input::ActionState state;
    return actions.GetAction(action, state) == input::ActionStatus::Ok && state.Pressed == true ? mRuleOrNull : nullptr;
}

bool PlayerFlashlight::StagePickup(const PickupBinding& pickup, PlayerScene& inoutScene) const noexcept
{
    if (mRuleOrNull == nullptr || &pickup.Grant != &mPickup || mState != FlashlightState::Available)
    {
        return false;
    }
    inoutScene.Lights[mLightIndex].Intensity = mRuleOrNull->ShouldStartOn == true ? mIntensity : 0;
    return true;
}

void PlayerFlashlight::Finish(bool hasAcceptedScene, PlayerScene& inoutScene) noexcept
{
    graphics::renderer::DirectLight& light = inoutScene.Lights[mLightIndex];
    if (hasAcceptedScene == false)
    {
        light.Intensity = mState == FlashlightState::CarriedOn ? mIntensity : 0;
        return;
    }
    mState = light.Intensity > 0 ? FlashlightState::CarriedOn : FlashlightState::CarriedOff;
    Report();
}

void PlayerFlashlight::Mount(math::Vector3 eyeWorld,
                             math::Quaternion orientation,
                             PlayerScene& inoutScene) const noexcept
{
    if (mRuleOrNull != nullptr)
    {
        graphics::renderer::DirectLight& light = inoutScene.Lights[mLightIndex];
        light.Position = eyeWorld + math::Rotate(orientation, mRuleOrNull->OffsetView);
        light.Direction = math::Rotate(orientation, {0, 0, -1});
    }
}

void PlayerFlashlight::Report() const noexcept
{
    if (mRuleOrNull != nullptr)
    {
        LUDUS_LOG_INFO(LOG_FLASHLIGHT,
                       "{} / Interact Behavior asset {}: Flashlight {}. Toggle with {}.",
                       mRuleOrNull->Entity,
                       mRuleOrNull->Asset,
                       mState == FlashlightState::Available   ? "available"
                       : mState == FlashlightState::CarriedOn ? "carried and on"
                                                              : "carried and off",
                       mRuleOrNull->Action);
    }
}
} // namespace ludus::first_person
