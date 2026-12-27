#pragma once

#include "player_pickup.h"

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/input/keyboard.h>

namespace ludus::first_person
{
inline constexpr input::ActionId FLASHLIGHT_ACTION = 1;
inline constexpr input::ActionId LANTERN_ACTION = 2;

enum class FlashlightState : foundation::uint8
{
    Available,
    CarriedOff,
    CarriedOn,
};

/// One inventory slot per Play session. Only its accepted state crosses a doorway.
class PlayerFlashlight final
{
public:
    [[nodiscard]] bool Open(const PlayableSnapshot& snapshot,
                            const PlayerSpawn& spawn,
                            FlashlightState previous,
                            PlayerScene& inoutScene) noexcept;
    [[nodiscard]] FlashlightState GetState() const noexcept;
    [[nodiscard]] WorldPickup* GetPickupOrNull() noexcept;
    [[nodiscard]] const PlayerBehaviorBinding* GetPressedOrNull(const input::InputSystem& actions) const noexcept;
    [[nodiscard]] bool StagePickup(const PickupBinding& pickup, PlayerScene& inoutScene) const noexcept;
    void Finish(bool hasAcceptedScene, PlayerScene& inoutScene) noexcept;
    void Mount(foundation::math::Vector3 eyeWorld,
               foundation::math::Quaternion orientation,
               PlayerScene& inoutScene) const noexcept;
    void Report() const noexcept;

private:
    const PlayerBehaviorBinding* mRuleOrNull = nullptr;
    WorldPickup mPickup;
    foundation::usize mLightIndex = 0;
    foundation::float32 mIntensity = 0;
    FlashlightState mState = FlashlightState::Available;
};
} // namespace ludus::first_person
