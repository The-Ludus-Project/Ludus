#pragma once

#include "player_scene.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/input/actions.h>

namespace ludus::first_person
{
enum class SwitchDecision : foundation::uint8
{
    None,
    OutOfReach,
    Blocked,
    Ready,
    StaleTarget,
    TurnedOn,
    TurnedOff,
    Rejected
};

struct SwitchProbe final
{
    SwitchDecision Decision = SwitchDecision::None;
    foundation::usize BindingIndex = 0;
    foundation::float64 DistanceSquared = 0;
};

/// One mounted World's typed rules and pending light transaction.
class PlayerSwitches final
{
public:
    [[nodiscard]] bool Open(const PlayableSnapshot& snapshot, PlayerScene& inoutScene) noexcept;
    [[nodiscard]] SwitchProbe Probe(foundation::math::Vector3d eyeWorld,
                                    const gameplay::traversal::WalkingController& walk) const noexcept;
    void ObserveInput(const input::ActionState& action, foundation::uint64 tick) noexcept;
    [[nodiscard]] bool Stage(const SwitchProbe& probe, foundation::uint64 tick, PlayerScene& inoutScene) noexcept;
    void Finish(bool hasAcceptedScene, PlayerScene& inoutScene) noexcept;

private:
    struct Binding final
    {
        PlayerSwitchBinding Rule;
        foundation::usize LightIndex = 0;
        foundation::float32 AuthoredIntensity = 0;
    };

    void report(const SwitchProbe& probe, SwitchDecision decision, foundation::uint64 tick) const noexcept;

    foundation::Array<Binding> mBindings;
    SwitchProbe mPending;
    foundation::uint64 mLastAttemptTick = 0;
    foundation::float32 mPreviousIntensity = 0;
    bool mWasHeld = false;
};

/// Toggle Light is one typed command, shared by the built-in action and the project behavior provider.
void TogglePlayerLight(foundation::float32 authoredIntensity, graphics::renderer::DirectLight& inoutLight) noexcept;
} // namespace ludus::first_person
